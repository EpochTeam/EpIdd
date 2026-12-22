// SPDX-License-Identifier: MS-PL
#pragma once

// EDID 1.4 base block of the EpIdd virtual monitor: one native mode,
// 1920x1080@60 (CEA-861 VIC 16 timing, 148.5 MHz), about 24" (531x299 mm).
//
// The block is built at compile time so the checksum cannot go stale when a
// byte is edited.

#include <array>
#include <cstddef>
#include <cstdint>

namespace epidd {

inline constexpr std::size_t kEdidSize = 128;
using EdidBlock = std::array<std::uint8_t, kEdidSize>;

namespace detail {

constexpr void PutText(EdidBlock& e, std::size_t offset, const char* text) {
    // Display descriptor text: up to 13 chars, terminated by 0x0A, padded
    // with spaces.
    std::size_t i = 0;
    for (; i < 13 && text[i] != '\0'; ++i) e[offset + i] = static_cast<std::uint8_t>(text[i]);
    if (i < 13) e[offset + i++] = 0x0A;
    for (; i < 13; ++i) e[offset + i] = 0x20;
}

constexpr EdidBlock MakeEdid() {
    EdidBlock e{};

    // Header.
    const std::uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    for (std::size_t i = 0; i < 8; ++i) e[i] = header[i];

    // Manufacturer ID "EPT" (5 bits per letter, big-endian): 0x1614.
    e[8] = 0x16;
    e[9] = 0x14;
    // Product code 0x0001, serial number 1 (little-endian).
    e[10] = 0x01;
    e[11] = 0x00;
    e[12] = 0x01;
    e[13] = 0x00;
    e[14] = 0x00;
    e[15] = 0x00;
    // Week unspecified, year 2026 (1990 + 36).
    e[16] = 0x00;
    e[17] = 36;
    // EDID 1.4.
    e[18] = 0x01;
    e[19] = 0x04;

    // Digital input, 8 bits per color, DisplayPort.
    e[20] = 0xA5;
    // Screen size 53 x 30 cm, gamma 2.2.
    e[21] = 53;
    e[22] = 30;
    e[23] = 120;
    // RGB 4:4:4, sRGB default color space, preferred timing is native.
    e[24] = 0x06;

    // sRGB chromaticity.
    const std::uint8_t chroma[10] = {0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54};
    for (std::size_t i = 0; i < 10; ++i) e[25 + i] = chroma[i];

    // No established timings (35..37 stay 0); standard timings unused.
    for (std::size_t i = 38; i < 54; ++i) e[i] = 0x01;

    // Descriptor 1 (54..71): detailed timing 1920x1080@60.
    const std::uint8_t dtd[18] = {
        0x02, 0x3A,        // pixel clock 148.50 MHz
        0x80, 0x18, 0x71,  // H active 1920, H blank 280
        0x38, 0x2D, 0x40,  // V active 1080, V blank 45
        0x58, 0x2C,        // H sync offset 88, width 44
        0x45, 0x00,        // V sync offset 4, width 5
        0x13, 0x2B, 0x21,  // image size 531 x 299 mm
        0x00, 0x00,        // no border
        0x1E,              // digital separate sync, +H +V
    };
    for (std::size_t i = 0; i < 18; ++i) e[54 + i] = dtd[i];

    // Descriptor 2 (72..89): range limits 50-75 Hz V, 30-83 kHz H, 160 MHz,
    // "range limits only" (no GTF/CVT formula).
    const std::uint8_t range[18] = {0x00, 0x00, 0x00, 0xFD, 0x00, 50,   75,   30,   83,
                                    16,   0x01, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20};
    for (std::size_t i = 0; i < 18; ++i) e[72 + i] = range[i];

    // Descriptor 3 (90..107): product name.
    e[93] = 0xFC;
    PutText(e, 95, "EpIdd Display");

    // Descriptor 4 (108..125): serial number string.
    e[111] = 0xFF;
    PutText(e, 113, "EPIDD0001");

    // No extension blocks; checksum makes the block sum to 0 mod 256.
    e[126] = 0x00;
    unsigned sum = 0;
    for (std::size_t i = 0; i < kEdidSize - 1; ++i) sum += e[i];
    e[127] = static_cast<std::uint8_t>((256 - (sum & 0xFF)) & 0xFF);
    return e;
}

constexpr bool ChecksumOk(const EdidBlock& e) {
    unsigned sum = 0;
    for (std::size_t i = 0; i < kEdidSize; ++i) sum += e[i];
    return (sum & 0xFF) == 0;
}

}  // namespace detail

inline constexpr EdidBlock kEdid = detail::MakeEdid();
static_assert(detail::ChecksumOk(kEdid), "EDID checksum");

}  // namespace epidd
