#pragma once

// Single product-version source, usable by C++, rc.exe and release scripts.
#define YUA_PRODUCT_VERSION(F) F(1, 4, 0)

#define YUA_VERSION_DOTTED(major, minor, patch) major.minor.patch
#define YUA_VERSION_NUMERIC(major, minor, patch) major, minor, patch, 0
#define YUA_VERSION_STRINGIZE_INNER(value) #value
#define YUA_VERSION_STRINGIZE(value) YUA_VERSION_STRINGIZE_INNER(value)
#define YUA_VERSION_WIDE_INNER(value) L##value
#define YUA_VERSION_WIDE(value) YUA_VERSION_WIDE_INNER(value)

#define YUA_VERSION_TEXT YUA_VERSION_STRINGIZE(YUA_PRODUCT_VERSION(YUA_VERSION_DOTTED))
#define YUA_VERSION_WTEXT YUA_VERSION_WIDE(YUA_VERSION_TEXT)
#define YUA_VERSION_NUMBER YUA_PRODUCT_VERSION(YUA_VERSION_NUMERIC)
