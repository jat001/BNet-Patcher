#pragma once

#include "controller.hpp"
#include "settings.hpp"

#include <Windows.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace bnp {

class TrayApp {
public:
    TrayApp(HINSTANCE instance, std::filesystem::path executablePath, Settings settings);
    ~TrayApp();
    TrayApp(const TrayApp&) = delete;
    TrayApp& operator=(const TrayApp&) = delete;

    bool initialize(std::string& error);
    int run();

private:
    static LRESULT CALLBACK trayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK statusWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handleTrayMessage(UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT handleStatusMessage(UINT message, WPARAM wParam, LPARAM lParam);

    bool createTrayIcon(std::string& error);
    void updateStatus();
    void showStatus();
    void showMenu();
    void openPath(const std::filesystem::path& path);
    void togglePause();
    void toggleStartup();
    void setOverallIcon(OverallStatus status);

    HINSTANCE instance_;
    std::filesystem::path executablePath_;
    std::filesystem::path directory_;
    Settings settings_;
    std::unique_ptr<Controller> controller_;
    HWND trayWindow_ = nullptr;
    HWND statusWindow_ = nullptr;
    HWND summary_ = nullptr;
    HWND productList_ = nullptr;
    HWND note_ = nullptr;
    HFONT font_ = nullptr;
    std::vector<HICON> icons_;
    OverallStatus iconStatus_ = OverallStatus::Gray;
    bool trayAdded_ = false;
    bool exiting_ = false;
    std::string startupError_;
};

} // namespace bnp
