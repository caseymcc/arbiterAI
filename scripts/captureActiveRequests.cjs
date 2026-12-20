// Bounded classic-dashboard evidence capture; no inference or arbiterAI-server.
// PLAYWRIGHT_MODULE may name an externally installed Playwright package.
// Usage: node scripts/captureActiveRequests.cjs /absolute/output/directory
const fs=require("node:fs");
const path=require("node:path");
const http=require("node:http");
const {chromium}=require(process.env.PLAYWRIGHT_MODULE||"playwright");

async function withClassicDashboard(run)
{
    const root=path.resolve(__dirname, "..");
    const source=fs.readFileSync(path.join(root, "src/server/dashboard.h"), "utf8");
    const html=source.match(/DASHBOARD_HTML=R"HTML\(([\s\S]*?)\)HTML";/)[1];
    const fixtureDir=path.join(root, "src/dashboard/tests/fixtures");
    const fixtures={
        "/api/version":"version.json",
        "/api/stats":"stats.json",
        "/api/stats/history?minutes=5":"history.json",
        "/api/stats/swaps":"swaps.json",
        "/api/hardware":"hardware.json",
        "/api/scheduler/jobs":"jobs.json",
        "/api/downloads":"downloads.json",
        "/api/logs?count=200":"logs.json",
        "/api/server/config":"serverConfig.json"
    };
    const requests=[];
    let jobs=JSON.parse(fs.readFileSync(path.join(fixtureDir, "jobs.json"), "utf8"));
    const server=http.createServer((req, res)=>
    {
        requests.push(req.url);
        if(req.url==="/dashboard/classic")
        {
            res.setHeader("Content-Type", "text/html; charset=utf-8");
            res.end(html);
            return;
        }
        res.setHeader("Content-Type", "application/json");
        if(req.url==="/api/scheduler/jobs")
        {
            res.end(JSON.stringify(jobs));
            return;
        }
        const fixture=fixtures[req.url];
        res.end(fixture?fs.readFileSync(path.join(fixtureDir, fixture)):"{}");
    });
    await new Promise(resolve=>server.listen(0, "127.0.0.1", resolve));
    let browser;
    try
    {
        browser=await chromium.launch({headless:true, args:["--disable-gpu"]});
        const page=await browser.newPage({
            viewport:{width:1280, height:800}, deviceScaleFactor:1,
            locale:"en-US", timezoneId:"UTC", colorScheme:"dark", reducedMotion:"reduce"
        });
        page.setDefaultTimeout(10000);
        await page.clock.install({time:new Date("2026-11-23T00:00:00Z")});
        await page.clock.pauseAt(new Date("2026-11-23T00:00:00Z"));
        await page.goto(`http://127.0.0.1:${server.address().port}/dashboard/classic`);
        await page.locator("#activeRequestTable tr").filter({hasText:"#113"}).waitFor();
        await page.locator("#downloadProgressSection").getByText(/42.5%/).waitFor();
        await run({page, browser, requests, jobs, setJobs:value=>{ jobs=value; }});
    }
    finally
    {
        if(browser)
            await browser.close();
        await new Promise(resolve=>server.close(resolve));
    }
}

async function main()
{
    const output=path.resolve(process.argv[2]);
    fs.mkdirSync(output, {recursive:true});
    await withClassicDashboard(async ({page, browser, requests, jobs})=>
    {
        const card=page.locator(".card").filter({has:page.locator("#activeRequestTable")});
        await card.scrollIntoViewIfNeeded();
        await card.screenshot({path:path.join(output, "classic-active-requests.png"), animations:"disabled"});
        fs.writeFileSync(path.join(output, "classic-capture.json"), JSON.stringify({
            viewport:{width:1280, height:800}, now:"2026-11-23T00:00:00Z",
            browser:browser.version(), jobs,
            scroll:await page.evaluate(()=>({x:scrollX, y:scrollY})),
            rows:await page.locator("#activeRequestTable tr").allTextContents(),
            requests
        }, null, 2)+"\n");
    });
}

module.exports={withClassicDashboard};
if(require.main===module)
{
    const deadline=setTimeout(()=>process.exit(1), 30000);
    main().catch(error=>
    {
        console.error(error);
        process.exitCode=1;
    }).finally(()=>clearTimeout(deadline));
}
