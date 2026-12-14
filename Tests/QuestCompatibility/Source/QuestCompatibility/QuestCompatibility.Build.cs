// SPDX-License-Identifier: MIT
using UnrealBuildTool;

public class QuestCompatibility : ModuleRules
{
	public QuestCompatibility(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new[] {
			"Core", "CoreUObject", "Engine", "GameplayTags", "SimpleCore", "SimpleQuest", "SimpleQuestEditor",
			"UnrealEd", "BlueprintGraph", "Slate", "SlateCore", "GraphEditor", "ToolMenus", "PropertyEditor", "InputCore"
		});
	}
}
