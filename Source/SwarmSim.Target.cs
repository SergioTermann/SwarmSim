using UnrealBuildTool;
public class SwarmSimTarget : TargetRules
{
	public SwarmSimTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.V6;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_6;
		ExtraModuleNames.Add("SwarmSim");
	}
}
