// Stands in for FsmpCall.cpp: FSMP's function called on the main thread, in Settle's own turn of the frame.
#include "FsmpCall.h"
namespace settle::fsmp
{
	std::optional<bool> SwapPhysicsFile(RE::Actor* a, const std::string& o, const std::string& n)
	{
		return mock::directSwap ? mock::directSwap(a->GetFormID(), o, n) : std::nullopt;
	}
}
