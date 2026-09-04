#include "AcousticTracingEditor.h"

#include "ContentBrowserMenuContexts.h"
#include "Engine/StaticMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "PropertyCustomizationHelpers.h"
#include "Sound/AcousticSoundMaterial.h"
#include "Sound/AcousticTracingBlueprintLibrary.h"
#include "ToolMenus.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "FAcousticTracingEditorModule"

FAcousticTracingEditorModule::FAcousticTracingEditorModule()
{
}

FAcousticTracingEditorModule::~FAcousticTracingEditorModule()
{
}

void FAcousticTracingEditorModule::StartupModule()
{
	RegisterMenus();
}

void FAcousticTracingEditorModule::ShutdownModule()
{
	// Deliberately do not unregister ToolMenus entries here: UToolMenus is a
	// lazy singleton that may already be garbage-collected during editor
	// shutdown, and touching it from the owner scope destructor crashed on exit
	// (access violation in ~FToolMenuOwnerScoped). The menu registry dies with
	// the editor process anyway.
}

void FAcousticTracingEditorModule::RegisterMenus()
{
	UToolMenus* ToolMenus = UToolMenus::Get();
	if (!ToolMenus)
	{
		return;
	}

	// Register with the explicit parent so the menu still inherits the standard
	// asset context menu sections. Registering it parent-less here (before the
	// content browser lazily builds the hierarchy) would break the inheritance
	// and hide most of the default right-click options.
	UToolMenu* Menu = ToolMenus->RegisterMenu(
		"ContentBrowser.AssetContextMenu.StaticMesh",
		"ContentBrowser.AssetContextMenu.StreamableRenderAsset");
	// Avoid duplicate entries if the module is reloaded in the same session.
	if (Menu->FindSection("AcousticTracing") != nullptr)
	{
		return;
	}
	FToolMenuSection& Section = Menu->AddSection("AcousticTracing", LOCTEXT("AcousticTracingSection", "Acoustic Tracing"));
	Section.AddMenuEntry(
		"AssignSoundMaterial",
		LOCTEXT("AssignSoundMaterial", "Assign Acoustic Sound Material..."),
		LOCTEXT("AssignSoundMaterialTooltip", "Attach an acoustic sound material to the selected static mesh asset(s); every instance uses it."),
		FSlateIcon(),
		FToolMenuExecuteAction::CreateStatic(&FAcousticTracingEditorModule::ExecuteAssignMaterial));
	Section.AddMenuEntry(
		"ClearSoundMaterial",
		LOCTEXT("ClearSoundMaterial", "Clear Acoustic Sound Material"),
		LOCTEXT("ClearSoundMaterialTooltip", "Remove the acoustic sound material from the selected static mesh asset(s)."),
		FSlateIcon(),
		FToolMenuExecuteAction::CreateStatic(&FAcousticTracingEditorModule::ExecuteClearMaterial));
}

UAcousticSoundMaterial* FAcousticTracingEditorModule::PickSoundMaterial()
{
	UAcousticSoundMaterial* Picked = nullptr;
	TSharedPtr<SWindow> Window;
	Window = SNew(SWindow)
		.Title(LOCTEXT("PickSoundMaterialTitle", "Select Acoustic Sound Material"))
		.ClientSize(FVector2D(440.f, 100.f))
		.SupportsMaximize(false)
		.SupportsMinimize(false);

	Window->SetContent(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(8.f)
		[
			SNew(SObjectPropertyEntryBox)
				.AllowedClass(UAcousticSoundMaterial::StaticClass())
				.AllowClear(false)
				.DisplayUseSelected(true)
				.DisplayBrowse(true)
				.OnObjectChanged_Lambda([&Picked](const FAssetData& InAssetData)
				{
					Picked = Cast<UAcousticSoundMaterial>(InAssetData.GetAsset());
				})
		]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(8.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(4.f)
			[
				SNew(SButton)
					.Text(LOCTEXT("OK", "OK"))
					.OnClicked_Lambda([&Window]() { Window->RequestDestroyWindow(); return FReply::Handled(); })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4.f)
			[
				SNew(SButton)
					.Text(LOCTEXT("Cancel", "Cancel"))
					.OnClicked_Lambda([&Window, &Picked]() { Picked = nullptr; Window->RequestDestroyWindow(); return FReply::Handled(); })
			]
		]);

	FSlateApplication::Get().AddModalWindow(Window.ToSharedRef(), nullptr);
	return Picked;
}

void FAcousticTracingEditorModule::ExecuteAssignMaterial(const FToolMenuContext& InContext)
{
	TArray<UStaticMesh*> Meshes;
	if (const UContentBrowserAssetContextMenuContext* MenuContext = InContext.FindContext<UContentBrowserAssetContextMenuContext>())
	{
		const TArray<FAssetData> Assets = MenuContext->GetSelectedAssetsOfType(UStaticMesh::StaticClass(), EIncludeSubclasses::No);
		for (const FAssetData& Asset : Assets)
		{
			if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset.GetAsset()))
			{
				Meshes.Add(Mesh);
			}
		}
	}

	if (Meshes.IsEmpty())
	{
		return;
	}

	UAcousticSoundMaterial* Material = PickSoundMaterial();
	if (!Material)
	{
		return;
	}

	for (UStaticMesh* Mesh : Meshes)
	{
		UAcousticTracingBlueprintLibrary::AssignMeshAcousticMaterial(Mesh, Material);
	}
}

void FAcousticTracingEditorModule::ExecuteClearMaterial(const FToolMenuContext& InContext)
{
	if (const UContentBrowserAssetContextMenuContext* MenuContext = InContext.FindContext<UContentBrowserAssetContextMenuContext>())
	{
		const TArray<FAssetData> Assets = MenuContext->GetSelectedAssetsOfType(UStaticMesh::StaticClass(), EIncludeSubclasses::No);
		for (const FAssetData& Asset : Assets)
		{
			if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset.GetAsset()))
			{
				UAcousticTracingBlueprintLibrary::ClearMeshAcousticMaterial(Mesh);
			}
		}
	}
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FAcousticTracingEditorModule, AcousticTracingEditor)
