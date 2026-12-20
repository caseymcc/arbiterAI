// Owned HTTP fixture + real classic renderer/timers; no inference or user server.
// Same Playwright environment as captureActiveRequests.cjs.
const assert=require("node:assert/strict");
const {test}=require("node:test");
const {withClassicDashboard}=require("./captureActiveRequests.cjs");

async function cells(page)
{
    return page.locator("#activeRequestTable tr").evaluateAll(rows=>
        rows.map(row=>Array.from(row.cells, cell=>cell.textContent.trim())));
}

async function poll(page, requests, expectedOutput)
{
    const count=()=>requests.filter(path=>path==="/api/scheduler/jobs").length;
    const before=count();
    const response=page.waitForResponse(response=>response.url().endsWith("/api/scheduler/jobs"));
    await page.clock.runFor(2000);
    await response;
    // This waits for the async refresh to render, without driving the clock further.
    await page.waitForFunction(expected=>
        document.querySelector("#activeRequestTable tr").textContent.includes(expected), expectedOutput);
    assert.equal(count(), before+1, "one jobs request per two-second interval");
}

test("ClassicMetricsAvailabilityAndFormatting", {timeout:25000}, async ()=>
{
    await withClassicDashboard(async ({page, requests, jobs, setJobs})=>
    {
        let rows=await cells(page);
        assert.deepEqual(rows[0].slice(4, 8), ["412", "1000.0", "60.0", "300ms"]);
        assert.deepEqual(rows[1].slice(4, 8), ["0", "—", "—", "—"]);
        for(const [value, expected] of [
            [0, ["0.0", "0.0", "0ms"]],
            [12.26, ["12.3", "12.3", "12ms"]],
            [1260, ["1260.0", "1260.0", "1.3s"]],
            [61000, ["61000.0", "61000.0", "1m 1s"]],
            [null, ["—", "—", "—"]],
            [undefined, ["—", "—", "—"]]])
        {
            jobs[0].completion_tokens++;
            for(const key of ["prompt_tokens_per_second", "generation_tokens_per_second", "latency_ms"])
                jobs[0][key]=value; // undefined fields disappear on the wire (older servers)
            setJobs(jobs);
            await poll(page, requests, String(jobs[0].completion_tokens));
            rows=await cells(page);
            assert.deepEqual(rows[0].slice(5, 8), expected, `metric value ${value}`);
        }
    });
});

test("ClassicSuccessiveTimerPolls", {timeout:25000}, async ()=>
{
    await withClassicDashboard(async ({page, requests, jobs, setJobs})=>
    {
        jobs[0]={...jobs[1], id:113, stage:"waiting", elapsed_ms:500};
        setJobs(jobs);
        await poll(page, requests, "Waiting");
        assert.deepEqual((await cells(page))[0].slice(2), ["Waiting", "0", "0", "—", "—", "—", "0.5s"]);
        const count=requests.filter(path=>path==="/api/scheduler/jobs").length;
        await page.clock.runFor(1000);
        assert.equal(requests.filter(path=>path==="/api/scheduler/jobs").length, count);
        jobs[0].stage="inferring";
        jobs[0].latency_ms=250;
        setJobs(jobs);
        const response=page.waitForResponse(response=>response.url().endsWith("/api/scheduler/jobs"));
        await page.clock.runFor(1000);
        await response;
        await page.waitForFunction(()=>document.querySelector("#activeRequestTable tr").textContent.includes("Inferring"));
        assert.deepEqual((await cells(page))[0].slice(4, 8), ["0", "—", "—", "250ms"]);
        Object.assign(jobs[0], {completion_tokens:2, prompt_tokens_per_second:1000,
            generation_tokens_per_second:4, elapsed_ms:9000});
        setJobs(jobs);
        await poll(page, requests, "9.0s");
        assert.deepEqual((await cells(page))[0].slice(4), ["2", "1000.0", "4.0", "250ms", "9.0s"]);
        Object.assign(jobs[0], {completion_tokens:6, generation_tokens_per_second:3, elapsed_ms:11000});
        setJobs(jobs);
        await poll(page, requests, "11.0s");
        const rows=await cells(page);
        assert.deepEqual(rows[0].slice(4), ["6", "1000.0", "3.0", "250ms", "11.0s"]);
        assert.deepEqual(rows[1].slice(4, 8), ["0", "—", "—", "—"]);
        setJobs([jobs[1]]);
        await poll(page, requests, "#114");
        await page.waitForFunction(()=>document.querySelectorAll("#activeRequestTable tr").length===1);
        assert.equal((await cells(page))[0][0], "#114");
        setJobs([]);
        await poll(page, requests, "No active requests");
        assert.deepEqual(await cells(page), [["No active requests"]]);
    });
});
