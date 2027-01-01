#include "commands/run.hpp"
#include "jage/platform/process.hpp"

int main() {
#if JAGE_HUB_WINDOW_FACE
    return jage::hub::run_main(jage::platform::process_arguments(), jage::hub::Face::Window);
#else
    return jage::hub::run_main(jage::platform::process_arguments(), jage::hub::Face::Console);
#endif
}
