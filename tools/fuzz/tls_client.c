/* apps/net/client.c for the TLS fuzz target: its socket calls renamed, so that fuzz_tls.c
   gives tls.c the bytes of the input instead of the network driver's. The address parsers
   x509.c uses stay as they are. */
#define net_tcp_send client_tcp_send
#define net_tcp_receive client_tcp_receive
#include "net/client.c"
