// Synthetic child process to exercise timeout/cancel. No input or network.
#include <chrono>
#include <thread>
int main() {
    std::this_thread::sleep_for(std::chrono::seconds(5));
    return 0;
}
