#include <iostream>

#include "lob/version.hpp"

// CLI driver stub. Real command parsing and engine wiring come later.
int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    std::cout << "lob_cli — Limit Order Book Matching Engine v"
              << lob::version_major << '.' << lob::version_minor << '.'
              << lob::version_patch << '\n';
    std::cout << "(engine not yet implemented)\n";
    return 0;
}
