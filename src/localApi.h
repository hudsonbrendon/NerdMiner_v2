#ifndef LOCAL_API_H
#define LOCAL_API_H

#define LOCAL_API_VERSION 1

// Starts mDNS + the HTTP API on first call after WiFi is up, then serves requests.
void localApiLoop();

#endif
