/**
 * @file test_version.cpp
 * @brief Unit tests for dotted release version parsing and comparison.
 */

#include "shell/data/version.hpp"

#include <cstdlib>
#include <iostream>

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #expr << "\n";                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

int main() {
    using namespace GkmLocalization::Data;

    const auto v1 = DottedVersion::Parse("v2.3.77\r\n");
    CHECK(v1.has_value());
    CHECK(v1->Normalize() == "2.3.77");

    CHECK(CompareVersions("2.3", "2.3.0") == 0);
    CHECK(CompareVersions("V2.3.77", "2.3.77") == 0);
    CHECK(CompareVersions("2.3.78", "2.3.77") == 1);
    CHECK(CompareVersions("2.3.76", "2.3.77") == -1);
    CHECK(CompareVersions("2.10.0", "2.9.99") == 1);
    CHECK(CompareVersions("3.0", "2.99.99") == 1);

    CHECK(!DottedVersion::Parse(""));
    CHECK(!DottedVersion::Parse("v"));
    CHECK(!DottedVersion::Parse("2..3"));
    CHECK(!DottedVersion::Parse("2.3.alpha"));
    CHECK(!CompareVersions("abc", "1.0.0").has_value());

    CHECK(IsVersionNewer("2.3.78", "2.3.77"));
    CHECK(!IsVersionNewer("2.3.77", "2.3.77"));
    CHECK(!IsVersionNewer("2.3.76", "2.3.77"));
    CHECK(!IsVersionNewer("invalid", "2.3.77"));

    std::cout << "loc_unit_version PASS\n";
    return 0;
}
