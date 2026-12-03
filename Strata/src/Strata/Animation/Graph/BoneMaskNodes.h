// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_BoneMasks.h
#pragma once

#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;

	// The bone mask nodes (Esoterica's): each outputs a bone mask value, a pointer to a BoneMaskTaskList it holds (valid
	// until its next update), which layers copy and evaluate per joint on the graph's binding when their blend runs. Masks
	// are computed once per update, whoever reads them.

	// "BoneMask": the graph's bone mask its Mask property names (per-joint weights with feathering, on the skeleton the
	// graph runs on).
	class BoneMaskNode : public BoneMaskValueNode
	{
	public:
		static constexpr const char* c_TypeName = "BoneMask";
		explicit BoneMaskNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		BoneMaskTaskList m_List;
	};

	// "FixedWeightBoneMask": the same Weight for every joint.
	class FixedWeightBoneMaskNode : public BoneMaskValueNode
	{
	public:
		static constexpr const char* c_TypeName = "FixedWeightBoneMask";
		explicit FixedWeightBoneMaskNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		BoneMaskTaskList m_List;
	};

	// "BoneMaskBlend": the Source mask blended towards the Target mask by the Weight input (0: Source, 1: Target). A blend
	// whose lists would not fit BoneMaskTaskList::c_MaxTasks keeps the mask of the larger weight.
	class BoneMaskBlendNode : public BoneMaskValueNode
	{
	public:
		static constexpr const char* c_TypeName = "BoneMaskBlend";
		static constexpr uint32_t c_SourcePin = 0;
		static constexpr uint32_t c_TargetPin = 1;
		static constexpr uint32_t c_WeightPin = 2;
		explicit BoneMaskBlendNode(const AnimationNodeInstantiation& instantiation);
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		BoneMaskValueNode* m_Source = nullptr;
		BoneMaskValueNode* m_Target = nullptr;
		FloatValueNode* m_Weight = nullptr;
		BoneMaskTaskList m_List;
	};

	// "BoneMaskSelector": the Option mask whose ID equals the Parameter input (an ID), else the Default mask (every joint
	// fully without one). The choice is made when the node starts; with SwitchDynamically it follows the parameter, blending
	// to the new mask over BlendTime seconds (a blend runs to its end before the next choice).
	class BoneMaskSelectorNode : public BoneMaskValueNode
	{
	public:
		static constexpr const char* c_TypeName = "BoneMaskSelector";
		static constexpr uint32_t c_MaxOptions = 16;
		static constexpr uint32_t c_ParameterPin = 0;
		static constexpr uint32_t c_DefaultPin = 1;
		static constexpr uint32_t c_FirstOptionPin = 2;
		explicit BoneMaskSelectorNode(const AnimationNodeInstantiation& instantiation);
		// The option in use (-1: the default) and, while blending, the one being blended to.
		int32_t GetSelectedOption() const { return m_Selected; }
		bool IsBlending() const { return m_IsBlending; }
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		int32_t SelectOption(GraphContext& context) const;
		const BoneMaskTaskList& GetOptionMask(GraphContext& context, int32_t option) const;
	private:
		IDValueNode* m_Parameter = nullptr;
		BoneMaskValueNode* m_Default = nullptr;
		std::vector<BoneMaskValueNode*> m_Options;
		std::vector<AnimationID> m_OptionIDs;
		float m_BlendTime = 0.1f;
		bool m_SwitchDynamically = false;
		int32_t m_Selected = -1;
		int32_t m_Next = -1;
		float m_TimeInBlend = 0.0f;
		bool m_IsBlending = false;
		BoneMaskTaskList m_List;
	};

	// "BoneMaskSwitch": the True mask while the Switch input is true, else the False mask; chosen when the node starts, and
	// with SwitchDynamically whenever the switch changes, blending over BlendTime seconds.
	class BoneMaskSwitchNode : public BoneMaskValueNode
	{
	public:
		static constexpr const char* c_TypeName = "BoneMaskSwitch";
		static constexpr uint32_t c_SwitchPin = 0;
		static constexpr uint32_t c_TruePin = 1;
		static constexpr uint32_t c_FalsePin = 2;
		explicit BoneMaskSwitchNode(const AnimationNodeInstantiation& instantiation);
		bool IsBlending() const { return m_IsBlending; }
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		const BoneMaskTaskList& GetMask(GraphContext& context, bool value) const;
	private:
		BoolValueNode* m_Switch = nullptr;
		BoneMaskValueNode* m_True = nullptr;
		BoneMaskValueNode* m_False = nullptr;
		float m_BlendTime = 0.1f;
		bool m_SwitchDynamically = false;
		bool m_Selected = false;
		float m_TimeInBlend = 0.0f;
		bool m_IsBlending = false;
		BoneMaskTaskList m_List;
	};

	// Registers the bone mask node types.
	void RegisterBoneMaskNodes(AnimationNodeRegistry& registry);

}
