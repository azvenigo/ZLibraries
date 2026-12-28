# ZHelpersTest

Checks the zhelpers functions that need no console, network or disk. Prints what fails and returns the number of failures. Not part of the main build:

    cmake -S TestApps/ZHelpersTest -B build/test
    cmake --build build/test --config Release
