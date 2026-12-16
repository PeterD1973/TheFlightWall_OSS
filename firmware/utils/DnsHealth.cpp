#include "utils/DnsHealth.h"
#include "utils/DnsRecovery.h"
#include "utils/TelnetLogger.h"
#include <WiFi.h>
#include "lwip/dns.h"

namespace
{
    typedef DnsRecovery::Probe  Probe;
    typedef DnsRecovery::Action Action;

    DnsRecovery g_recovery;

    // The gateway is on the LAN, so it answers a connect within milliseconds — with a
    // refusal if it has nothing listening, which is still an answer.  Only silence
    // takes the whole timeout.
    constexpr uint32_t kGatewayProbeMs      = 1000;
    constexpr uint32_t kGatewayAnsweredMs   = 600;
    // The internet by address, and the host itself.
    constexpr uint32_t kInternetProbeMs     = 2000;
    constexpr uint32_t kHostProbeMs         = 1500;
    // Probes are shared by every failure within this window.
    constexpr uint32_t kProbeSharedMs       = 10000;
    // After a reconnect: time to see the old link drop, and to bring the new one up.
    constexpr uint32_t kDropWaitMs          = 3000;
    constexpr uint32_t kReconnectWaitMs     = 12000;

    void setServer(uint8_t slot, const IPAddress &addr)
    {
        ip_addr_t a;
        ip_addr_set_ip4_u32(&a, (uint32_t)addr);
        dns_setserver(slot, &a);
    }

    // Does the router answer at all?  A WiFi link can report "connected" at full
    // signal and still carry nothing; this is what tells.
    bool gatewayAnswers(const IPAddress &gw)
    {
        if ((uint32_t)gw == 0)
            return false;                        // no lease
        WiFiClient c;
        const uint32_t t0 = millis();
        const bool ok = c.connect(gw, 53, kGatewayProbeMs) != 0;
        const uint32_t took = millis() - t0;
        c.stop();
        return ok || took < kGatewayAnsweredMs;
    }

    // Can the internet be reached by address alone?  Separates "DNS is broken" from
    // "nothing is getting out", which look identical from a failed lookup.
    bool internetReachableByIp()
    {
        WiFiClient c;
        const bool ok = c.connect(IPAddress(1, 1, 1, 1), 443, kInternetProbeMs) != 0;
        c.stop();
        return ok;
    }

    // Probe the network, sharing a recent result rather than repeating it.  The
    // internet probe is skipped when the gateway is already silent: it cannot succeed.
    Probe assess()
    {
        const uint32_t now = millis();
        if (g_recovery.probeFresh(now, kProbeSharedMs))
            return g_recovery.lastProbe();

        const IPAddress gw = WiFi.gatewayIP();
        Probe p;
        const char *verdict;
        if (!gatewayAnswers(gw))
        {
            p       = Probe::GatewayDead;
            verdict = "the link is down although WiFi says connected";
        }
        else if (!internetReachableByIp())
        {
            p       = Probe::InternetDown;
            verdict = "the router's internet is down";
        }
        else
        {
            p       = Probe::InternetUp;
            verdict = "the network is fine";
        }
        Log.printf("Net: gateway %s %s, internet by address (1.1.1.1:443) %s — %s\n",
                   gw.toString().c_str(),
                   p == Probe::GatewayDead ? "silent" : "answers",
                   p == Probe::InternetUp ? "reachable"
                       : p == Probe::GatewayDead ? "not probed" : "unreachable",
                   verdict);
        g_recovery.recordProbe(millis(), p);
        return p;
    }

    void logState(const char *host, uint8_t failures)
    {
        Log.printf("DNS: lookup of %s failed (%u in a row) — wifi=%d ip=%s gw=%s dns=%s,%s rssi=%d\n",
                   host, (unsigned)failures, (int)WiFi.status(),
                   WiFi.localIP().toString().c_str(),
                   WiFi.gatewayIP().toString().c_str(),
                   WiFi.dnsIP(0).toString().c_str(),
                   WiFi.dnsIP(1).toString().c_str(),
                   (int)WiFi.RSSI());
    }

    // Replace the DHCP-supplied servers with the gateway and public resolvers,
    // leaving out the one that has just stopped answering.  The next DHCP lease
    // overwrites slot 0 again, which is the right outcome once the router is healthy.
    void useFallbackServers()
    {
        const IPAddress current = WiFi.dnsIP(0);
        const IPAddress candidates[] = { WiFi.gatewayIP(), IPAddress(1, 1, 1, 1), IPAddress(8, 8, 8, 8) };
        uint8_t slot = 0;
        for (const IPAddress &c : candidates)
        {
            if ((uint32_t)c == 0 || c == current)
                continue;
            setServer(slot, c);
            Log.printf("DNS: server %u set to %s\n", (unsigned)slot, c.toString().c_str());
            if (++slot == 2)
                break;
        }
    }

    // Re-associate, which also renews DHCP and reloads the DNS list.  Blocks until the
    // link and a lease are back or kReconnectWaitMs passes.
    //
    // WiFi.reconnect() returns before the stack has processed the disconnect, so for a
    // moment status() still reads "connected" with the old address; waiting on that
    // alone returns at once without waiting for anything.  So wait for the link to drop
    // first, then for it to come back with an address.
    void reconnectWifi()
    {
        Log.println("Net: reconnecting WiFi");
        const uint32_t start = millis();
        WiFi.reconnect();

        bool dropped = false;
        while (millis() - start < kDropWaitMs)
        {
            if (WiFi.status() != WL_CONNECTED) { dropped = true; break; }
            delay(50);
        }
        const uint32_t droppedAt = millis() - start;

        while ((WiFi.status() != WL_CONNECTED || (uint32_t)WiFi.localIP() == 0) &&
               millis() - start < kReconnectWaitMs)
            delay(250);

        const bool up = WiFi.status() == WL_CONNECTED && (uint32_t)WiFi.localIP() != 0;
        if (dropped)
            Log.printf("Net: link dropped after %u ms, %s after %u ms (ip %s, dns %s)\n",
                       (unsigned)droppedAt, up ? "back up" : "still down",
                       (unsigned)(millis() - start), WiFi.localIP().toString().c_str(),
                       WiFi.dnsIP(0).toString().c_str());
        else
            Log.printf("Net: no disconnect seen within %u ms; link is %s (ip %s, dns %s)\n",
                       (unsigned)kDropWaitMs, up ? "up" : "down",
                       WiFi.localIP().toString().c_str(), WiFi.dnsIP(0).toString().c_str());
    }

    void act(Action a)
    {
        if (a == Action::SetFallbackServers)
            useFallbackServers();
        else if (a == Action::ReconnectWifi)
            reconnectWifi();
    }
}

bool DnsHealth::resolve(const char *host)
{
    if (g_recovery.shouldSkip(millis()))
        return false;

    IPAddress addr;
    if (WiFi.hostByName(host, addr))
    {
        if (g_recovery.lastFailed())
            Log.printf("DNS: lookups working again (%s -> %s, dns %s)\n", host,
                       addr.toString().c_str(), WiFi.dnsIP(0).toString().c_str());
        g_recovery.onSuccess();
        return true;
    }

    logState(host, g_recovery.consecutiveFailures() + 1);
    act(g_recovery.onFailure(millis(), assess()));
    return false;
}

bool DnsHealth::networkOkAfterConnectFailure(const char *host, uint16_t port)
{
    // Can the host be reached with a plain TCP connect?  If so the network is fine, and
    // what failed is above it: a TLS hello that went unanswered, or a server that has
    // fallen over after accepting the connection.
    IPAddress ip;
    if (WiFi.hostByName(host, ip))
    {
        WiFiClient c;
        const bool tcp = c.connect(ip, port, kHostProbeMs) != 0;
        c.stop();
        Log.printf("Net: %s resolved to %s — plain TCP to port %u %s\n", host,
                   ip.toString().c_str(), (unsigned)port,
                   tcp ? "connects (the TLS hello went unanswered)" : "does not connect");
        if (tcp)
        {
            g_recovery.recordProbe(millis(), Probe::InternetUp);
            return true;
        }
    }

    const Probe p = assess();
    if (p == Probe::InternetUp)
        return true;                 // the network is fine: this host, or its server, is not

    act(g_recovery.onLinkProblem(millis(), p));
    return false;
}

bool DnsHealth::lookupsFailing()
{
    return g_recovery.lastFailed();
}

bool DnsHealth::networkDownWithin(uint32_t withinMs)
{
    return g_recovery.networkDown(millis(), withinMs);
}
