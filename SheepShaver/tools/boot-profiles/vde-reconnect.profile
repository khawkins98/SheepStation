# Production-path VDE reconnect probe. The companion runner owns a private
# vde_switch, waits for the pre-guest armed marker, then replaces that endpoint.
INHERIT=heavy-finder
LABEL=vde-reconnect
TIMEOUT=45
ENV=NS_TEST_VDE_RECONNECT=1
EXPECT=VDE-PROBE phase=reset generation=4 PASS;;VDE-NET state=stopped opens=4 closes=4 live=0
