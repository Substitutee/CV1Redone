#pragma once
#include <string>
class TouchLink;
std::string ReceiverPort();
void StartReceiver(TouchLink* driver);
void StopReceiver();
