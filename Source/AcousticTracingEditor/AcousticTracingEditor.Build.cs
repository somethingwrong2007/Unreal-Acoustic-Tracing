using UnrealBuildTool;

public class AcousticTracingEditor : ModuleRules
{
	public AcousticTracingEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"AcousticTracing",
			"UnrealEd",
			"ContentBrowser",
			"Slate",
			"SlateCore",
			"ToolMenus",
			"PropertyEditor",
			"InputCore",
		});
	}
}
