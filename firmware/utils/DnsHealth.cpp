#include "utils/DnsHealth.h"
#include "utils/DnsRecovery.h"
#include "utils/TelnetLogger.h"
#include <WiFi.h>
#include "lwip/dns.h"

namespace
{
    DnsRecovery g_recovery;

    // Time allowed for the raw-IP reachability probe; a dead route costs all of it.
    constexpr uint32_t kProbeTimeoutMs     = 2000;
    // Time allowed for the link and a DHCP lease to come back after a reconnect.
    constexpr uint32_t kReconnectWaitMs    = 10000;

    void setServer(uint8_t slot, const IPAddress &addr)
    {
        ip_addr_t a;
        ip_addr_set_ip4_u32(&a, (uint32_t)addr);
        dns_setserver(slot, &a);
    }

    // Can the internet be reached by address alone?  Separates "DNS is broken" from
    // "nothing is getting out", which look identical from a failed lookup.
    bool internetReachableByIp()
    {
        WiFiClient c;
        const bool ok = c.connect(IPAddress(1, 1, 1, 1), 443, kProbeTimeoutMs) != 0;
        c.stop();
        return ok;
    }

    void logState(const char *host, uint8_t failures, bool probe)
    {
        Log.printf("DNS: lookup of %s failed (%u in a row) — wifi=%d ip=%s gw=%s dns=%s,%s rssi=%d\n",
                   host, (unsigned)failures, (int)WiFi.status(),
                   WiFi.localIP().toString().c_str(),
                   WiFi.gatewayIP().toString().c_str(),
                   WiFi.dnsIP(0).toString().c_str(),
                   WiFi.dnsIP(1).toString().c_str(),
                   (int)WiFi.RSSI());
        if (probe)
            Log.printf("DNS: internet by address (1.1.1.1:443) is %s\n",
                       internetReachableByIp() ? "reachable — resolver problem"
                                               : "unreachable — link or route problem");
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
    void reconnectWifi()
    {
        Log.println("DNS: still failing — reconnecting WiFi");
        WiFi.reconnect();
        const uint32_t start = millis();
        while ((WiFi.status() != WL_CONNECTED || (uint32_t)WiFi.localIP() == 0) &&
               millis() - start < kReconnectWaitMs)
            delay(250);
        Log.printf("DNS: WiFi %s after reconnect (ip %s, dns %s)\n",
                   WiFi.status() == WL_CONNECTED ? "up" : "still down",
                   WiFi.localIP().toString().c_str(),
                   WiFi.dnsIP(0).toString().c_str());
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

    const uint8_t failures = g_recovery.consecutiveFailures() + 1;
    const DnsRecovery::Action action = g_recovery.onFailure(millis());

    // Probe on the first failure of an episode and whenever the ladder moves a rung:
    // each probe can cost kProbeTimeoutMs, so not on every failure.
    logState(host, failures, failures == 1 || action != DnsRecovery::Action::None);

    if (action == DnsRecovery::Action::SetFallbackServers)
        useFallbackServers();
    else if (action == DnsRecovery::Action::ReconnectWifi)
        reconnectWifi();
    return false;
}

bool DnsHealth::lookupsFailing()
{
    return g_recovery.lastFailed();
}
