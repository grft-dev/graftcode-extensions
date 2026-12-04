#pragma once

#include <string>

// HTTP GET used only by the live test to read nsqd /stats. The plugin itself does not use port 4151.
std::string NsqHttpGet(const std::string& host, unsigned short port, const std::string& path);
