// A hand-written script module (no SDK) that describes two classes through the C ABI directly. The environment
// variable STRATA_TEST_MALFORMED_CASE, read when the module loads, selects a defect (or a crash) for the validation and
// crash containment tests; without it the module is valid.

#include "StrataScript/ScriptABI.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace
{

	int s_InstanceStorage = 0;
	// "ChangesDescriptors": the first Create clears the functions of every class descriptor, as if the module had
	// overwritten its memory. The engine must keep calling the functions it read while loading.
	bool s_ChangeDescriptorsInCreate = false;
	// "ThrowsInCreate": Create lets a C++ exception escape (there is no SDK to catch it).
	bool s_ThrowInCreate = false;

	void ClearDescriptorFunctions();

	[[noreturn]] void ThrowOnPurpose(const char* message)
	{
		throw std::runtime_error(message);
	}

	uint32_t Create(StrataScriptContext*, StrataScriptEntityID, StrataScriptInstance* outInstance)
	{
		if (s_ThrowInCreate)
			ThrowOnPurpose("Create threw on purpose");
		if (s_ChangeDescriptorsInCreate)
			ClearDescriptorFunctions();
		*outInstance = &s_InstanceStorage;
		return StrataScriptResult_Ok;
	}

	uint32_t Destroy(StrataScriptInstance)
	{
		return StrataScriptResult_Ok;
	}

	// Contact callbacks called so far ("OlderClass"); every field reads as this count.
	int64_t s_ContactCalls = 0;

	uint32_t GetField(StrataScriptInstance, uint32_t, StrataScriptValue* outValue)
	{
		*outValue = StrataScriptValue {};
		outValue->Type = StrataScriptValueType_Int;
		outValue->As.Int = s_ContactCalls;
		return StrataScriptResult_Ok;
	}

	uint32_t CountContact(StrataScriptInstance, const StrataScriptCollision*)
	{
		s_ContactCalls++;
		return StrataScriptResult_Ok;
	}

	// The UI callbacks ("OlderUIClass") count like contacts.
	uint32_t CountUIClick(StrataScriptInstance, StrataScriptEntityID)
	{
		s_ContactCalls++;
		return StrataScriptResult_Ok;
	}

	uint32_t CountUIValueChanged(StrataScriptInstance, StrataScriptEntityID, float)
	{
		s_ContactCalls++;
		return StrataScriptResult_Ok;
	}

	uint32_t CountUIFocusChanged(StrataScriptInstance, StrataScriptEntityID, bool)
	{
		s_ContactCalls++;
		return StrataScriptResult_Ok;
	}

	uint32_t CountUISubmit(StrataScriptInstance, StrataScriptEntityID)
	{
		s_ContactCalls++;
		return StrataScriptResult_Ok;
	}

	// OnJointBreak ("OlderJointBreakClass") counts like contacts.
	uint32_t CountJointBreak(StrataScriptInstance, const StrataScriptJointBreak*)
	{
		s_ContactCalls++;
		return StrataScriptResult_Ok;
	}

	uint32_t SetField(StrataScriptInstance, uint32_t, const StrataScriptValue*)
	{
		return StrataScriptResult_Ok;
	}

	StrataScriptString Text(const char* text)
	{
		return StrataScriptString { text, static_cast<uint64_t>(std::strlen(text)) };
	}

	bool Is(const char* testCase, const char* name)
	{
		return testCase && std::strcmp(testCase, name) == 0;
	}

	StrataScriptFieldDesc s_Fields[2];
	const StrataScriptFieldDesc* s_FieldPointers[2];
	const StrataScriptFieldDesc* s_DuplicateFieldPointers[2];
	StrataScriptClassDesc s_Classes[2];
	const StrataScriptClassDesc* s_ClassPointers[2];

	void ClearDescriptorFunctions()
	{
		for (StrataScriptClassDesc& descriptor : s_Classes)
		{
			descriptor.Create = nullptr;
			descriptor.Destroy = nullptr;
			descriptor.GetField = nullptr;
			descriptor.SetField = nullptr;
		}
	}

	void CrashNow()
	{
		volatile int* pointer = nullptr;
		*pointer = 42;
	}

	// "CrashInStaticInitialization" / "CrashInStaticDestruction": a static object crashes while the library loads
	// (before the engine calls any entry point) or while it unloads.
	class StaticCrasher
	{
	public:
		StaticCrasher()
		{
			const char* testCase = std::getenv("STRATA_TEST_MALFORMED_CASE");
			if (Is(testCase, "CrashInStaticInitialization"))
				CrashNow();
			m_CrashWhenDestroyed = Is(testCase, "CrashInStaticDestruction");
		}

		~StaticCrasher()
		{
			if (m_CrashWhenDestroyed)
				CrashNow();
		}
	private:
		bool m_CrashWhenDestroyed = false;
	};

	StaticCrasher s_StaticCrasher;

}

ST_SCRIPT_EXTERN_C ST_SCRIPT_EXPORT uint32_t StrataScript_GetABIVersion(void)
{
	return ST_SCRIPT_ABI_VERSION;
}

ST_SCRIPT_EXTERN_C ST_SCRIPT_EXPORT uint32_t StrataScript_Load(const StrataScriptHostAPI* host, uint32_t, StrataScriptModuleAPI* outModule)
{
	// The engine's struct has room for this module's description (StructSize is its size; see StrataScriptModuleAPI).
	if (outModule->StructSize < sizeof(StrataScriptModuleAPI))
		return StrataScriptResult_ABIMismatch;

	const char* testCase = std::getenv("STRATA_TEST_MALFORMED_CASE");
	if (Is(testCase, "Throws"))
		ThrowOnPurpose("StrataScript_Load threw on purpose");
	if (Is(testCase, "Exception"))
	{
		host->ReportException(Text("Broken on purpose"));
		return StrataScriptResult_Exception;
	}
	if (Is(testCase, "Rejected"))
		return StrataScriptResult_InvalidArgument;

	// Two valid classes, "First" and "Second", with one Int field each.
	for (int index = 0; index < 2; index++)
	{
		StrataScriptFieldDesc& field = s_Fields[index];
		field = StrataScriptFieldDesc {};
		field.StructSize = sizeof(StrataScriptFieldDesc);
		field.Type = StrataScriptValueType_Int;
		field.Name = Text(index == 0 ? "A" : "B");
		field.DefaultValue.Type = StrataScriptValueType_Int;
		field.DefaultValue.As.Int = index;
		s_FieldPointers[index] = &field;

		StrataScriptClassDesc& descriptor = s_Classes[index];
		descriptor = StrataScriptClassDesc {};
		descriptor.StructSize = sizeof(StrataScriptClassDesc);
		descriptor.FieldCount = 1;
		descriptor.Name = Text(index == 0 ? "First" : "Second");
		descriptor.Fields = &s_FieldPointers[index];
		descriptor.Create = &Create;
		descriptor.Destroy = &Destroy;
		descriptor.GetField = &GetField;
		descriptor.SetField = &SetField;
		s_ClassPointers[index] = &descriptor;
	}

	*outModule = StrataScriptModuleAPI {};
	outModule->StructSize = sizeof(StrataScriptModuleAPI);
	outModule->ABIVersion = ST_SCRIPT_ABI_VERSION;
	outModule->Name = Text("Malformed");
	outModule->ClassCount = 2;
	outModule->Classes = s_ClassPointers;

	if (Is(testCase, "DuplicateClass"))
		s_Classes[1].Name = Text("First");
	else if (Is(testCase, "EmptyClassName"))
		s_Classes[0].Name = Text("");
	else if (Is(testCase, "MissingCreate"))
		s_Classes[1].Create = nullptr;
	else if (Is(testCase, "NullClass"))
		s_ClassPointers[1] = nullptr;
	else if (Is(testCase, "SmallClass"))
		s_Classes[0].StructSize = 8;
	else if (Is(testCase, "OlderClass"))
	{
		// Both classes have contact callbacks, but "First" describes itself as built before they were appended: the engine
		// must not read them.
		for (StrataScriptClassDesc& descriptor : s_Classes)
		{
			descriptor.OnCollisionEnter = &CountContact;
			descriptor.OnCollisionExit = &CountContact;
			descriptor.OnTriggerEnter = &CountContact;
			descriptor.OnTriggerExit = &CountContact;
		}
		s_Classes[0].StructSize = static_cast<uint32_t>(offsetof(StrataScriptClassDesc, OnCollisionEnter));
	}
	else if (Is(testCase, "OlderUIClass"))
	{
		// Both classes have the UI callbacks, but "First" describes itself as built before they were appended.
		for (StrataScriptClassDesc& descriptor : s_Classes)
		{
			descriptor.OnUIClick = &CountUIClick;
			descriptor.OnUIValueChanged = &CountUIValueChanged;
			descriptor.OnUIFocusChanged = &CountUIFocusChanged;
			descriptor.OnUISubmit = &CountUISubmit;
		}
		s_Classes[0].StructSize = static_cast<uint32_t>(offsetof(StrataScriptClassDesc, OnUIClick));
	}
	else if (Is(testCase, "OlderSubmitClass"))
	{
		// Both classes have every UI callback, but "First" describes itself as built before OnUISubmit was appended.
		for (StrataScriptClassDesc& descriptor : s_Classes)
		{
			descriptor.OnUIClick = &CountUIClick;
			descriptor.OnUIValueChanged = &CountUIValueChanged;
			descriptor.OnUIFocusChanged = &CountUIFocusChanged;
			descriptor.OnUISubmit = &CountUISubmit;
		}
		s_Classes[0].StructSize = static_cast<uint32_t>(offsetof(StrataScriptClassDesc, OnUISubmit));
	}
	else if (Is(testCase, "OlderJointBreakClass"))
	{
		// Both classes have OnJointBreak, but "First" describes itself as built before it was appended.
		for (StrataScriptClassDesc& descriptor : s_Classes)
			descriptor.OnJointBreak = &CountJointBreak;
		s_Classes[0].StructSize = static_cast<uint32_t>(offsetof(StrataScriptClassDesc, OnJointBreak));
	}
	else if (Is(testCase, "BadFieldType"))
		s_Fields[0].Type = 999;
	else if (Is(testCase, "BadDefault"))
		s_Fields[0].DefaultValue.Type = StrataScriptValueType_Float;
	else if (Is(testCase, "DuplicateField"))
	{
		s_DuplicateFieldPointers[0] = &s_Fields[0];
		s_DuplicateFieldPointers[1] = &s_Fields[0];
		s_Classes[0].FieldCount = 2;
		s_Classes[0].Fields = s_DuplicateFieldPointers;
	}
	else if (Is(testCase, "SmallModule"))
		outModule->StructSize = 8;
	else if (Is(testCase, "TooManyClasses"))
		outModule->ClassCount = 1u << 20;
	else if (Is(testCase, "NullClassList"))
		outModule->Classes = nullptr;
	s_ChangeDescriptorsInCreate = Is(testCase, "ChangesDescriptors");
	s_ThrowInCreate = Is(testCase, "ThrowsInCreate");
	return StrataScriptResult_Ok;
}
