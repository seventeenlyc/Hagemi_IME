#include "windows_wasapi_capture.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>
int main() {
    using namespace hagemi::voice_capture;
    static_assert(!kReviewedHardwareCaptureEnabled, "This hosted test must never open real audio devices");
    WindowsWasapiCapture device;
    if (device.open()) return 1;
    PcmFrame frame;
    if (device.read(frame, kReadWaitMs) != ReadStatus::Fault || frame.size()) return 2;
    if (!std::all_of(frame.data(),frame.data()+kFrameCapacity,[](std::uint8_t c){return c==0;})) return 3;
    device.interrupt();
    device.close();
    device.close();
    if (device.open()) return 4;
    std::cout << "Windows WASAPI adapter linked; compile-time hardware gate refuses all opens PASS\n";
}
