using UnrealBuildTool;
public class SwarmSimTarget : TargetRules
{
	public SwarmSimTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = Target.Version.MinorVersion >= 7 ? BuildSettingsVersion.Latest : BuildSettingsVersion.V5;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_6;
		ExtraModuleNames.Add("SwarmSim");
	}
}
