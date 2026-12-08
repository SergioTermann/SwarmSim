using UnrealBuildTool;
public class SwarmSimEditorTarget : TargetRules
{
	public SwarmSimEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.V5;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_6;
		ExtraModuleNames.Add("SwarmSim");
	}
}
