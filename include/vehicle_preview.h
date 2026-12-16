// vehicle_preview.h
// BZR Open Shim - 3D vehicle preview for OpenShim shell screens: the stock MP
// vehicle picker's cUI_VehiclePreviewWindow on the "SniperTex" render target.
// One owner at a time; Open declines while the stock picker holds the slots.
// Any fault turns it off for the session (the caller shows a picture instead).
#pragma once

#include "shell_screens.h"

#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace VehiclePreview
        {
            // Resolve the engine rows once (install time).
            void Bind();
            // Build the preview window under `panel` at `rect` (design space).
            void Open(void* panel, const ShellScreens::Rect& rect, const char* name);
            // Show the model for a mesh stem (Db::PreviewMeshStem); false = none.
            // `paintVariantKey`: null = effective configured paint for this entity;
            // "" or "stock" = stock paint; otherwise a SpPlayerPaint::kVariants key.
            bool Show(const std::string& stem, const char* paintVariantKey = nullptr);
            // Repaint the currently shown preview entity in place without reloading.
            void Repaint(const char* paintVariantKey);
            void Hide();
            // Once per shell frame while the owning screen is up: spin and camera.
            void Tick();
            // Give the viewport and model back; call when the owning screen closes.
            void Close();
            // Close only when `name` (the Open name) still owns the preview.
            void CloseFor(const char* name);
            // The mesh stem Show takes for an ODF name (database_screen.cpp).
            std::string MeshStemForOdf(const std::string& odfName);
        }
    }
}
