#pragma once

#include <string>

namespace mirage::inspector
{
	std::string SelfTest(); // Game thread. Empty if all checks passed.
}
