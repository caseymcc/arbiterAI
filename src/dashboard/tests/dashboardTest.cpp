#include "dashboardTest.h"

#include <gweni/platforms/renderers/slotRenderer.h>

#include <filesystem>
#include <fstream>

extern std::string g_shotDir;

const std::string &shotDir()
{
    static std::string dir=[]()
    {
        std::string path=g_shotDir.empty()?::testing::TempDir()+"dashboard_shots":g_shotDir;
        std::filesystem::create_directories(path);
        return path;
    }();
    return dir;
}

nlohmann::json loadFixture(const std::string &name)
{
    std::ifstream file(std::string(DASHBOARD_FIXTURE_DIR)+"/"+name);
    EXPECT_TRUE(file.good())<<"no fixture "<<name;
    return nlohmann::json::parse(file, nullptr, false);
}

void DashboardTest::SetUp()
{
    gweni::app::HeadlessOptions options;
    options.size=initialSize();
    options.preloadGlyphFallbacks=false;
    m_headless=std::make_unique<gweni::app::Headless>(options);
    ASSERT_TRUE(m_headless->ok())<<m_headless->error();

    m_data.setJson("/api/version", loadFixture("version.json"));
    m_data.setJson("/api/stats", loadFixture("stats.json"));
    m_data.setJson("/api/hardware", loadFixture("hardware.json"));
    m_data.setJson("/api/stats/history?minutes=5&min_count=10", loadFixture("history.json"));
    m_data.setJson("/api/stats/swaps", loadFixture("swaps.json"));
    m_data.setJson("/api/scheduler/jobs", loadFixture("jobs.json"));
    m_data.setJson("/api/downloads", loadFixture("downloads.json"));
    m_data.setJson("/api/storage", loadFixture("storage.json"));
    m_data.setJson("/api/storage/models", loadFixture("storageModels.json"));
    m_data.setJson("/api/storage/cleanup/preview", loadFixture("cleanupPreview.json"));
    m_data.setJson("/api/logs?count=200", loadFixture("logs.json"));
    m_data.setJson("/api/server/config", loadFixture("serverConfig.json"));
    m_data.setJson("/api/server/startup-options?accelerator=vulkan", loadFixture("startupOptionsVulkan.json"));
    m_data.setJson("/api/server/startup-options?accelerator=cuda", loadFixture("startupOptionsCuda.json"));
    m_data.setJson("/api/runtime-options", loadFixture("runtimeOptions.json"));
}

void DashboardTest::TearDown()
{
    m_app.reset();
    m_headless.reset();
}

void DashboardTest::start(const std::string &url)
{
    m_app=std::make_unique<arbiterAI::dashboard::DashboardApp>(m_headless->canvas(), m_data, url,
        [this](const std::string &path) { m_pushed.push_back(path); }, []() { return FixtureNow; });
    frames(2);
}

void DashboardTest::click(gweni::controls::Base *control)
{
    const gweni::Rect &bounds=control->getBounds();
    gweni::Point centre=control->localPosToCanvas(gweni::Point(bounds.w/2, bounds.h/2));
    m_headless->click(centre.x, centre.y);
    frames(2);
}

void DashboardTest::resize(const gweni::Point &size)
{
    ASSERT_GT(size.x, 0);
    ASSERT_GT(size.y, 0);
    ASSERT_TRUE(m_headless->shell().device->resizeTarget(size));
    m_headless->renderer()->setViewRect(gweni::Rect(0, 0, size.x, size.y));
    m_headless->canvas()->setSize(size.x, size.y);
    frames(2);
}

std::string DashboardTest::shot(const std::string &name)
{
    std::string path=shotDir()+"/"+name+".png";
    // Headless::savePng uses its cached initial size, even after a target resize.
    const gweni::Rect &view=m_headless->renderer()->viewRect();
    EXPECT_TRUE(gweni::app::writeRendererPng(*m_headless->renderer(), view.w, view.h, path))<<path;
    return path;
}
