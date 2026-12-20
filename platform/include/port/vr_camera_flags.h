#pragma once

// Additional flag in word 25 of the port_gx_camera payload.
#define PORT_GX_CAMERA_BEE_WALL 256  // Bee Mario is using a honeycomb surface's gravity
#define PORT_GX_CAMERA_RABBIT_PIPE 512
#define PORT_GX_CAMERA_ROSALINA_REVEAL 1024
#define PORT_GX_CAMERA_GRAVITY_ARROWS 2048

#ifdef __cplusplus
extern "C" {
#endif
void port_vr_rabbit_pipe_begin(const void* host);
int port_vr_is_rabbit_pipe(const void* host);
#ifdef __cplusplus
}
#endif
