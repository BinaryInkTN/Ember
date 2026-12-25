#ifndef AROMA_NAT_H
#define AROMA_NAT_H

#include <stdbool.h>


void nat_open(int tcp_port);
void nat_close(void);

void nat_forget(void);

typedef enum { NAT_OFF, NAT_CONNECTING, NAT_READY, NAT_FAILED } NatState;

NatState nat_status(int *percent);


int nat_dial(const char *host, int port);

#define NAT_MAX_ATTEMPTS 5
int nat_attempt(void);

bool nat_wait_address(int timeout_ms);

#endif
