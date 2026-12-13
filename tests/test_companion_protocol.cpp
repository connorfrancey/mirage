// The companion's wire layout and key rules (loader/include/mirage/companion_protocol.h)
#include "mirage/companion_protocol.h"

#include <gtest/gtest.h>

#include <cstring>

using namespace mirage::companion;

TEST(CompanionProtocol, LayoutIsFixedWidth)
{
	// Both bitnesses compile this header: these sizes must not depend on the target
	EXPECT_EQ(sizeof(MessageHeader), 32u);
	EXPECT_EQ(sizeof(TelemetrySample), 64u);
	EXPECT_EQ(offsetof(TelemetryBlock, samples), 32u);
	EXPECT_LE(sizeof(TelemetryBlock), 4u * 1024u * 1024u);
}

TEST(CompanionProtocol, KeysAreFileNamesOnly)
{
	EXPECT_TRUE(IsValidKey("replay-01_a"));
	EXPECT_FALSE(IsValidKey(""));
	EXPECT_FALSE(IsValidKey("../secret"));   // A path separator never reaches the store
	EXPECT_FALSE(IsValidKey("a\\b"));
	EXPECT_FALSE(IsValidKey("a b"));
	char full[kKeyChars];
	std::memset(full, 'a', sizeof full);     // No terminator within kKeyChars
	EXPECT_FALSE(IsValidKey(full));
	char max[kKeyChars] = {};
	std::memset(max, 'a', kKeyChars - 1);    // The longest key that fits with its terminator
	EXPECT_TRUE(IsValidKey(max));
}
