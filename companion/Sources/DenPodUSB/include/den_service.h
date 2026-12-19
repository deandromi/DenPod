#ifndef DEN_SERVICE_H
#define DEN_SERVICE_H
#include <stdint.h>
int32_t den_service_request(uint32_t device, uint8_t action, uint8_t reply[16]);
#endif
