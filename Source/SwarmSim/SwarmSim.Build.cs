using UnrealBuildTool;
public class SwarmSim : ModuleRules
{
	public SwarmSim(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] {
			"Core", "CoreUObject", "Engine", "InputCore", "ProceduralMeshComponent",
			"Slate", "SlateCore", "Sockets", "Networking", "Json", "JsonUtilities", "RenderCore"
		});
	}
}
