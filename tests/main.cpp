#include <string>

#include "jage/platform/process.hpp"
#include "jage/test/test.hpp"

int main(int argc, char** argv) {
    // no suite reaches the compiled public source; a test that needs one names a server of its own
    if (std::string set; !jage::platform::get_env("JAGE_HUB_TEST_SOURCE", set)) (void)jage::platform::set_env("JAGE_HUB_TEST_SOURCE", "off");
    return jage::test::run(argc, argv);
}
