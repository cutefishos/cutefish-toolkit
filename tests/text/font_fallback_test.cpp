// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <fontconfig/fontconfig.h>
#include <unistd.h>

#include "include/core/SkFontMgr.h"
#include "include/core/SkTypeface.h"
#include "modules/skparagraph/include/FontCollection.h"

#include "ui/text_context.h"

using namespace cutefish::ui;

namespace {

// Private characters at the end of Unicode, which no installed font has.
constexpr SkUnichar kFirstCharacter = 0x10f800;

uint32_t readInteger(const std::string& bytes, size_t at, int size)
{
    uint32_t value = 0;
    for (int i = 0; i < size; ++i)
        value = value << 8 | uint8_t(bytes[at + size_t(i)]);
    return value;
}

// Leaves the font only the private characters: a character map (format 12)
// of one group takes the place of its own.
void mapPrivateCharacters(std::string& bytes)
{
    const uint32_t tables = readInteger(bytes, 4, 2);
    for (uint32_t i = 0; i < tables; ++i) {
        const size_t record = 12 + 16 * size_t(i);
        if (bytes.compare(record, 4, "cmap") != 0)
            continue;
        std::string map;
        const auto append = [&map](uint32_t value, int size) {
            while (size-- > 0)
                map.push_back(char(value >> (8 * size)));
        };
        append(0, 2); // Version
        append(1, 2); // One subtable: Windows, full Unicode, right after
        append(3, 2);
        append(10, 2);
        append(12, 4);
        append(12, 2); // Format
        append(0, 2);
        append(28, 4); // Length
        append(0, 4);
        append(1, 4); // One group: first and last character, first glyph
        append(kFirstCharacter, 4);
        append(kFirstCharacter + 0x1ff, 4);
        append(36, 4);
        ASSERT_LE(map.size(), readInteger(bytes, record + 12, 4));
        bytes.replace(readInteger(bytes, record + 8, 4), map.size(), map);
        return;
    }
    FAIL() << "The font has no character map";
}

// A font with characters no other has, for the program to add.
class FontFallbackTest : public testing::Test
{
protected:
    void SetUp() override
    {
        std::ifstream source(CUTEFISH_TOOLKIT_TEST_DATA_DIR "/fonts/NotoSans-Medium.ttf", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(source)), {});
        ASSERT_NO_FATAL_FAILURE(mapPrivateCharacters(bytes));
        m_path = std::filesystem::temp_directory_path() / ("font-fallback-" + std::to_string(getpid()) + ".ttf");
        std::ofstream(m_path, std::ios::binary) << bytes;
    }

    void TearDown() override { std::filesystem::remove(m_path); }

    bool addFont()
    {
        return FcConfigAppFontAddFile(FcConfigGetCurrent(), reinterpret_cast<const FcChar8*>(m_path.c_str()));
    }

    // Whether a font has the character. Answers are remembered, so each
    // question takes another character.
    bool found(int index)
    {
        return m_text.fontCollection()->getFallbackManager()->matchFamilyStyleCharacter(
            nullptr, SkFontStyle(), nullptr, 0, kFirstCharacter + index) != nullptr;
    }

    TextContext m_text {"C"};
    std::filesystem::path m_path;
};

} // namespace

TEST_F(FontFallbackTest, FollowsTheFontsTheProgramAddsAndRemoves)
{
    EXPECT_FALSE(found(0));

    ASSERT_TRUE(addFont());
    EXPECT_TRUE(found(1));

    FcConfigAppFontClear(FcConfigGetCurrent());
    EXPECT_FALSE(found(2));
    // Of a page of characters not looked at before.
    EXPECT_FALSE(found(0x100));

    ASSERT_TRUE(addFont());
    EXPECT_TRUE(found(3));
}
