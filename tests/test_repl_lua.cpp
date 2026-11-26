#include "runtime/lua/lua_vm.h"

#include <gtest/gtest.h>

TEST(ReplLua, ReportsErrorsFromResultFormattingAndKeepsTheVmUsable)
{
    mirage::lua::State state;
    const auto result = state.Run("return setmetatable({}, {__tostring = function() error('bad format') end})");
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.error.find("bad format"), std::string::npos);
    EXPECT_EQ(state.Run("return 6 * 7").value, "42");
}
