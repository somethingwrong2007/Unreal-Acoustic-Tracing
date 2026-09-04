#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

// Editor integration: content-browser context menu actions for StaticMesh
// assets (assign/clear the acoustic sound material on one or many meshes).
class FAcousticTracingEditorModule : public IModuleInterface
{
public:
	FAcousticTracingEditorModule();
	virtual ~FAcousticTracingEditorModule() override;
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	void RegisterMenus();

	static void ExecuteAssignMaterial(const FToolMenuContext& InContext);
	static void ExecuteClearMaterial(const FToolMenuContext& InContext);
	static class UAcousticSoundMaterial* PickSoundMaterial();
};
