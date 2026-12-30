#include "FsmpCall.h"

#include <Windows.h>

namespace settle::fsmp
{
	namespace
	{
		using SwapFn = bool(RE::StaticFunctionTag*, RE::Actor*, RE::BSFixedString, RE::BSFixedString, bool, bool);

		// FSMP registers its functions through the same CommonLib class, so the C++ function sits in the object the script
		// engine keeps. This only opens that (protected) member.
		struct Native : RE::NativeFunction<SwapFn>
		{
			static const std::function<SwapFn>& Function(const RE::NativeFunction<SwapFn>& a_fn) { return a_fn.*(&Native::_stub); }
		};

		// Whether a_ptr points into FSMP's DLL, and (a_code) into its code or its data.
		bool InFsmp(const void* a_ptr, bool a_code)
		{
			HMODULE module = nullptr;
			if (!a_ptr || !::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
							  static_cast<LPCWSTR>(a_ptr), &module) ||
				module != ::GetModuleHandleW(L"hdtsmp64.dll")) {
				return false;
			}
			MEMORY_BASIC_INFORMATION info{};
			if (!::VirtualQuery(a_ptr, &info, sizeof(info)) || info.State != MEM_COMMIT) {
				return false;
			}
			const bool code = (info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
			return code == a_code;
		}

		// The object must be exactly what CommonLib builds for this signature: its class and the std::function in it from
		// FSMP's DLL, holding a plain function (stored inside the std::function, so its last pointer points at itself).
		bool Expected(RE::BSScript::IFunction* a_fn)
		{
			static_assert(sizeof(std::function<SwapFn>) == 0x40);
			if (!a_fn || !a_fn->GetIsNative() || !a_fn->GetIsStatic() || a_fn->GetParamCount() != 5) {
				return false;
			}
			const auto* words = reinterpret_cast<const void* const*>(a_fn);
			constexpr std::size_t kFunction = 0x50 / 8;
			return InFsmp(words[0], false) && InFsmp(words[kFunction], false) && InFsmp(words[kFunction + 1], true) &&
			       words[kFunction + 7] == words + kFunction;
		}
	}

	std::optional<bool> SwapPhysicsFile(RE::Actor* a_actor, const std::string& a_old, const std::string& a_new)
	{
		auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm || !a_actor) {
			return std::nullopt;
		}
		// looked up every time: the script engine may build its types again when a save is loaded
		RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> type;
		if (!vm->GetScriptObjectType("DynamicHDT", type) || !type) {
			return std::nullopt;
		}
		RE::BSTSmartPointer<RE::BSScript::IFunction> fn;
		const auto*                                  funcs = type->GetGlobalFuncIter();
		for (std::uint32_t i = 0; i < type->GetNumGlobalFuncs(); ++i) {
			if (funcs[i].func && funcs[i].func->GetName() == "SwapPhysicsFile") {
				fn = funcs[i].func;
				break;
			}
		}
		const bool  usable = Expected(fn.get());
		static bool told = false;
		if (!std::exchange(told, true)) {
			if (usable) {
				SKSE::log::info("FSMP's SwapPhysicsFile is called directly, on the main thread (nothing is drawn during a rebuild)");
			} else {
				SKSE::log::warn("FSMP's SwapPhysicsFile can't be called directly; Settle goes through the script engine (an actor may flicker for a frame)");
			}
		}
		if (!usable) {
			return std::nullopt;
		}
		return Native::Function(*static_cast<RE::NativeFunction<SwapFn>*>(fn.get()))(
			nullptr, a_actor, RE::BSFixedString(a_old.c_str()), RE::BSFixedString(a_new.c_str()), false, false);
	}
}
