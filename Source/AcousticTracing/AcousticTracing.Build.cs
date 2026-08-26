using UnrealBuildTool;

public class AcousticTracing : ModuleRules
{
	public AcousticTracing(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"DeveloperSettings",
			"AudioMixer",
			"AudioExtensions",
			"SignalProcessing",
			"Projects",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
		});

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.Add("Settings");
		}
	}
}
