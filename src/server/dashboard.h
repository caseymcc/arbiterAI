#ifndef _ARBITERAI_SERVER_DASHBOARD_H_
#define _ARBITERAI_SERVER_DASHBOARD_H_

#include <string>

namespace arbiterAI
{
namespace server
{

const std::string DASHBOARD_HTML=R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>ArbiterAI Dashboard</title>
<style>
*
{
    margin: 0;
    padding: 0;
    box-sizing: border-box;
}
body
{
    font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif;
    background: #0f1117;
    color: #e0e0e0;
    line-height: 1.6;
}
.header
{
    background: #1a1d27;
    border-bottom: 1px solid #2a2d3a;
    padding: 16px 24px;
    display: flex;
    align-items: center;
    justify-content: space-between;
}
.header-title-block
{
    display: flex;
    flex-direction: column;
    gap: 6px;
}
.header h1
{
    font-size: 20px;
    color: #7c8aff;
}
.header-links
{
    display: flex;
    gap: 14px;
    flex-wrap: wrap;
}
.header-link
{
    color: #7c8aff;
    text-decoration: none;
    font-size: 13px;
}
.header-link:hover
{
    text-decoration: underline;
}
.header .status
{
    font-size: 13px;
    color: #888;
}
.header .status .dot
{
    display: inline-block;
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: #4caf50;
    margin-right: 6px;
    vertical-align: middle;
}
.version-badge
{
    font-size: 12px;
    color: #888;
    background: #2a2d3a;
    padding: 2px 8px;
    border-radius: 4px;
    margin-left: 8px;
    font-weight: normal;
    vertical-align: middle;
}
.container
{
    max-width: 1400px;
    margin: 0 auto;
    padding: 20px 24px;
}
.grid
{
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(320px, 1fr));
    gap: 16px;
    margin-bottom: 20px;
}
.card
{
    background: #1a1d27;
    border: 1px solid #2a2d3a;
    border-radius: 8px;
    padding: 16px;
}
.card h2
{
    font-size: 14px;
    color: #888;
    text-transform: uppercase;
    letter-spacing: 0.5px;
    margin-bottom: 12px;
}
.stat-row
{
    display: flex;
    justify-content: space-between;
    padding: 6px 0;
    border-bottom: 1px solid #1f2230;
}
.stat-row:last-child
{
    border-bottom: none;
}
.stat-label
{
    color: #999;
    font-size: 13px;
}
.stat-value
{
    color: #e0e0e0;
    font-size: 13px;
    font-weight: 500;
}
.stat-big
{
    font-size: 28px;
    font-weight: 600;
    color: #7c8aff;
    margin-bottom: 4px;
}
table
{
    width: 100%;
    border-collapse: collapse;
    font-size: 13px;
}
th
{
    text-align: left;
    padding: 8px 10px;
    color: #888;
    font-weight: 500;
    border-bottom: 1px solid #2a2d3a;
}
td
{
    padding: 8px 10px;
    border-bottom: 1px solid #1f2230;
}
.badge
{
    display: inline-block;
    padding: 2px 8px;
    border-radius: 4px;
    font-size: 11px;
    font-weight: 600;
    text-transform: uppercase;
}
.badge-loaded
{
    background: #1b3a2a;
    color: #4caf50;
}
.badge-ready
{
    background: #2a3040;
    color: #7c8aff;
}
.badge-unloaded
{
    background: #2a2020;
    color: #888;
}
.badge-downloading
{
    background: #2a2a10;
    color: #f0c040;
}
.badge-cooldown
{
    background: #1a2a3a;
    color: #64b5f6;
}
.badge-error
{
    background: #3a1a1a;
    color: #ef5350;
}
.badge-paused
{
    background: #3a2a10;
    color: #ffb74d;
}
.pause-banner
{
    display: none;
    background: #2e2210;
    border-bottom: 1px solid #8a6020;
    color: #ffb74d;
    padding: 10px 24px;
    font-size: 14px;
}
.pause-banner.active
{
    display: block;
}
.pause-banner .pause-note
{
    color: #b0956a;
    font-size: 12px;
    margin-top: 2px;
}
.btn
{
    padding: 4px 12px;
    border: 1px solid #2a2d3a;
    background: #1a1d27;
    color: #ccc;
    border-radius: 4px;
    cursor: pointer;
    font-size: 12px;
    margin-right: 4px;
}
.btn:hover
{
    background: #252838;
    color: #fff;
}
.btn-danger
{
    border-color: #5a2020;
}
.btn-danger:hover
{
    background: #3a1515;
    color: #ff6060;
}
.btn-disabled
{
    opacity: 0.4;
    cursor: not-allowed;
}
.btn-toggle
{
    padding: 2px 8px;
    font-size: 11px;
}
.btn-toggle.active
{
    background: #1b3a2a;
    border-color: #4caf50;
    color: #4caf50;
}
.storage-bar-outer
{
    background: #1f2230;
    border-radius: 4px;
    height: 24px;
    margin: 8px 0;
    overflow: hidden;
    position: relative;
}
.storage-bar-fill
{
    height: 100%;
    border-radius: 4px;
    background: linear-gradient(90deg, #4a6cf7, #7c8aff);
    transition: width 0.5s ease;
}
.storage-bar-text
{
    position: absolute;
    top: 0;
    left: 0;
    right: 0;
    height: 100%;
    display: flex;
    align-items: center;
    justify-content: center;
    font-size: 12px;
    color: #e0e0e0;
    font-weight: 500;
}
.storage-info
{
    display: flex;
    justify-content: space-between;
    font-size: 12px;
    color: #888;
    margin-bottom: 4px;
}
.row-fresh
{
    border-left: 3px solid #4caf50;
}
.row-stale
{
    border-left: 3px solid #f0c040;
}
.row-old
{
    border-left: 3px solid #ff4444;
}
.progress-inline
{
    display: inline-block;
    width: 120px;
    height: 12px;
    background: #1f2230;
    border-radius: 3px;
    overflow: hidden;
    vertical-align: middle;
    margin-right: 6px;
}
.progress-inline-fill
{
    height: 100%;
    background: linear-gradient(90deg, #4a6cf7, #7c8aff);
    transition: width 0.3s ease;
}
.chart-container
{
    height: 120px;
    position: relative;
    margin-top: 8px;
}
.chart-svg
{
    width: 100%;
    height: 100%;
}
.gpu-bar
{
    background: #1f2230;
    border-radius: 4px;
    height: 20px;
    margin: 4px 0;
    overflow: hidden;
}
.gpu-bar-fill
{
    height: 100%;
    border-radius: 4px;
    transition: width 0.5s ease;
}
.gpu-bar-vram
{
    background: linear-gradient(90deg, #4a6cf7, #7c8aff);
}
.gpu-bar-util
{
    background: linear-gradient(90deg, #4caf50, #66cc66);
}
.cpu-bar-fill
{
    background: linear-gradient(90deg, #f0a030, #f0c040);
}
.gpu-row
{
    margin-bottom: 8px;
}
.heap-tooltip-wrap
{
    position: relative;
    display: inline;
    cursor: help;
    border-bottom: 1px dotted #666;
}
.heap-tooltip-wrap .heap-tooltip
{
    display: none;
    position: absolute;
    bottom: 120%;
    right: 0;
    background: #1a1d2e;
    border: 1px solid #2a2d3e;
    border-radius: 6px;
    padding: 8px 10px;
    white-space: nowrap;
    font-size: 11px;
    color: #ccc;
    z-index: 100;
    box-shadow: 0 4px 12px rgba(0,0,0,0.4);
    line-height: 1.6;
}
.heap-tooltip-wrap:hover .heap-tooltip
{
    display: block;
}
.gpu-label
{
    display: flex;
    justify-content: space-between;
    font-size: 12px;
    color: #999;
    margin-bottom: 2px;
}
#tpsChart
{
    stroke: #7c8aff;
    fill: none;
    stroke-width: 2;
}
#promptChart
{
    stroke: #4caf50;
    fill: none;
    stroke-width: 2;
}
#genChart
{
    stroke: #f0c040;
    fill: none;
    stroke-width: 2;
}
.chart-grid line
{
    stroke: #1f2230;
    stroke-width: 1;
}
.chart-label
{
    fill: #666;
    font-size: 10px;
}
.chart-legend
{
    display: flex;
    gap: 16px;
    margin-top: 6px;
    font-size: 11px;
    color: #999;
}
.chart-legend-dot
{
    display: inline-block;
    width: 10px;
    height: 10px;
    border-radius: 2px;
    margin-right: 4px;
    vertical-align: middle;
}
.log-panel
{
    background: #0d0f14;
    border: 1px solid #2a2d3a;
    border-radius: 6px;
    font-family: 'Menlo', 'Consolas', 'Courier New', monospace;
    font-size: 12px;
    line-height: 1.5;
    max-height: 400px;
    overflow-y: auto;
    padding: 8px 0;
}
.log-panel.collapsed
{
    max-height: 0;
    padding: 0;
    border: none;
    overflow: hidden;
}
.log-entry
{
    padding: 1px 12px;
    white-space: pre-wrap;
    word-break: break-all;
}
.log-entry:hover
{
    background: #161922;
}
.log-ts
{
    color: #555;
    margin-right: 8px;
}
.log-level
{
    display: inline-block;
    width: 52px;
    font-weight: 600;
    margin-right: 6px;
}
.log-level-trace { color: #666; }
.log-level-debug { color: #888; }
.log-level-info  { color: #4caf50; }
.log-level-warning { color: #f0c040; }
.log-level-error { color: #ff4444; }
.log-level-critical { color: #ff2222; font-weight: 800; }
.log-msg
{
    color: #ccc;
}
.log-toolbar
{
    display: flex;
    align-items: center;
    gap: 8px;
    margin-bottom: 8px;
}
.log-toolbar select
{
    background: #1a1d27;
    color: #ccc;
    border: 1px solid #2a2d3a;
    border-radius: 4px;
    padding: 4px 8px;
    font-size: 12px;
}
.log-toolbar label
{
    color: #888;
    font-size: 12px;
    display: flex;
    align-items: center;
    gap: 4px;
}
.log-toolbar input[type="checkbox"]
{
    accent-color: #7c8aff;
}
.settings-note
{
    font-size: 12px;
    color: #888;
    margin-bottom: 12px;
}
.settings-grid
{
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(240px, 1fr));
    gap: 12px;
}
.settings-row
{
    display: flex;
    flex-direction: column;
    gap: 6px;
}
.settings-label-row
{
    display: flex;
    justify-content: space-between;
    align-items: center;
    font-size: 12px;
}
.settings-label-row label
{
    color: #ccc;
    font-weight: 500;
}
.settings-hint
{
    color: #777;
}
.settings-select
{
    background: #11141c;
    color: #ddd;
    border: 1px solid #2a2d3a;
    border-radius: 6px;
    padding: 8px 10px;
    font-size: 12px;
}
.settings-actions
{
    display: flex;
    justify-content: space-between;
    align-items: center;
    gap: 12px;
    margin-top: 14px;
    flex-wrap: wrap;
}
.settings-message
{
    min-height: 18px;
    font-size: 12px;
    color: #7c8aff;
}
.settings-message.error
{
    color: #ff8080;
}
.settings-message.success
{
    color: #7bd88f;
}
.card-header-row
{
    display: flex;
    justify-content: space-between;
    align-items: center;
    margin-bottom: 12px;
    cursor: pointer;
}
.card-header-row h2
{
    margin-bottom: 0;
}
.collapse-icon
{
    color: #888;
    font-size: 16px;
    transition: transform 0.2s;
    user-select: none;
}
.collapse-icon.open
{
    transform: rotate(180deg);
}
</style>
</head>
<body>
<div class="header">
    <div class="header-title-block">
        <h1>ArbiterAI Dashboard <span id="versionBadge" class="version-badge"></span><span id="llamaBadge" class="version-badge"></span></h1>
        <div class="header-links">
            <a href="/dashboard/classic/config" class="header-link">Configuration</a>
            <a href="/dashboard/classic/storage" class="header-link">Downloaded Models</a>
        </div>
    </div>
    <div class="status"><span class="dot" id="statusDot"></span><span id="statusText">Connected</span></div>
</div>
<div class="pause-banner" id="pauseBanner">
    <strong>&#9208; Inference paused</strong> &mdash; <span id="pauseReason"></span> <span id="pauseDuration"></span>
    <div class="pause-note">Loaded models stay resident. Queued and running requests resume when the lock is released.</div>
</div>
<div class="container">
    <div class="grid">
        <div class="card">
            <h2>Performance</h2>
            <div class="stat-row"><span class="stat-label">Prompt Speed</span><span class="stat-value" id="avgPromptTps">0.0 t/s</span></div>
            <div class="stat-row"><span class="stat-label">Generation Speed</span><span class="stat-value" id="avgGenTps">0.0 t/s</span></div>
            <div class="stat-row"><span class="stat-label">Active Requests</span><span class="stat-value" id="activeReqs">0</span></div>
            <div class="stat-row"><span class="stat-label">Total Inferences</span><span class="stat-value" id="totalInferences">0</span></div>
            <div class="stat-row"><span class="stat-label">Model Swaps</span><span class="stat-value" id="totalSwaps">0</span></div>
        </div>
        <div class="card">
            <h2>System Memory</h2>
            <div class="stat-row"><span class="stat-label">Total RAM</span><span class="stat-value" id="totalRam">-</span></div>
            <div class="stat-row"><span class="stat-label">Free RAM</span><span class="stat-value" id="freeRam">-</span></div>
            <div class="stat-row"><span class="stat-label">CPU Cores</span><span class="stat-value" id="cpuCores">-</span></div>
            <div class="gpu-label" style="margin-top:6px;"><span>CPU Usage</span><span id="cpuUsage">-</span></div>
            <div class="gpu-bar"><div class="gpu-bar-fill cpu-bar-fill" id="cpuBar" style="width:0%"></div></div>
        </div>
        <div class="card">
            <h2>Processing Speed Over Time</h2>
            <div class="chart-container">
                <svg class="chart-svg" id="tpsChartSvg" viewBox="0 0 430 120" preserveAspectRatio="none">
                    <g class="chart-grid" id="chartGrid"></g>
                    <g id="chartYLabelsLeft"></g>
                    <g id="chartYLabelsRight"></g>
                    <polyline id="promptChart" points=""></polyline>
                    <polyline id="genChart" points=""></polyline>
                </svg>
            </div>
            <div class="chart-legend">
                <span><span class="chart-legend-dot" style="background:#4caf50;"></span>Prompt (tokens in/s)</span>
                <span><span class="chart-legend-dot" style="background:#f0c040;"></span>Generation (tokens out/s)</span>
            </div>
        </div>
    </div>
    <div class="grid">
        <div class="card" style="grid-column: 1 / -1;">
            <h2>GPUs</h2>
            <div id="gpuList"><span style="color:#666;">No GPUs detected</span></div>
        </div>
    </div>
    <div class="card" style="margin-bottom:20px;">
        <h2>Loaded Models <a href="/dashboard/classic/storage" style="float:right;font-size:12px;color:#7c8aff;text-decoration:none;font-weight:normal;text-transform:none;letter-spacing:normal;">Downloaded Models &rarr;</a></h2>
        <table>
            <thead>
                <tr>
                    <th>Model</th>
                    <th>Variant</th>
                    <th>State</th>
                    <th>Context</th>
                    <th>Max Context</th>
                    <th>GPU(s)</th>
                    <th>VRAM (MB)</th>
                    <th>RAM (MB)</th>
                    <th>Pinned / Locked</th>
                    <th>Actions</th>
                </tr>
            </thead>
            <tbody id="modelTable">
                <tr><td colspan="10" style="color:#666;text-align:center;">No models loaded</td></tr>
            </tbody>
        </table>
    </div>
    <div class="card" style="margin-bottom:20px;">
        <h2>Active Requests</h2>
        <div id="downloadProgressSection" style="margin:8px 0;"></div>
        <div style="max-height:360px;overflow-y:auto;">
            <table>
                <thead>
                    <tr>
                        <th>Job</th>
                        <th>Model</th>
                        <th>Status</th>
                        <th>Input Tokens</th>
                        <th>Output Tokens</th>
                        <th>Prompt t/s</th>
                        <th>Gen t/s</th>
                        <th>Latency</th>
                        <th>Total Time</th>
                    </tr>
                </thead>
                <tbody id="activeRequestTable">
                    <tr><td colspan="9" style="color:#666;text-align:center;">No active requests</td></tr>
                </tbody>
            </table>
        </div>
    </div>
    <div class="grid">
        <div class="card">
            <h2>Recent Inferences</h2>
            <table>
                <thead><tr><th>Job</th><th>Status</th><th>Model</th><th>Prompt t/s</th><th>Gen t/s</th><th>Prompt</th><th>Completion</th><th title="From the request until it got a slot: the queue, tokenizing, and a model load when one was needed">Wait</th><th title="From the start of processing until the end: the prompt and the generation">Processing</th><th title="From the request until its output was complete">Total</th></tr></thead>
                <tbody id="inferenceTable">
                    <tr><td colspan="10" style="color:#666;text-align:center;">No recent inferences</td></tr>
                </tbody>
            </table>
        </div>
        <div class="card">
            <h2>Recent Swaps</h2>
            <table>
                <thead><tr><th>From</th><th>To</th><th>Time (ms)</th></tr></thead>
                <tbody id="swapTable">
                    <tr><td colspan="3" style="color:#666;text-align:center;">No recent swaps</td></tr>
                </tbody>
            </table>
        </div>
    </div>
    <div class="card" style="margin-bottom:20px;">
        <div class="card-header-row" onclick="toggleLogPanel()">
            <h2>Server Log</h2>
            <span class="collapse-icon open" id="logCollapseIcon">&#x25BC;</span>
        </div>
        <div class="log-toolbar" id="logToolbar">
            <select id="logLevelFilter" onchange="refreshLogs(true)">
                <option value="">All levels</option>
                <option value="trace">Trace</option>
                <option value="debug">Debug</option>
                <option value="info">Info</option>
                <option value="warning">Warning</option>
                <option value="error">Error</option>
                <option value="critical">Critical</option>
            </select>
            <label><input type="checkbox" id="logAutoScroll" checked onchange="refreshLogs(true)"> Live</label>
        </div>
        <div class="log-panel" id="logPanel">
            <div class="log-entry" style="color:#666;">Loading logs...</div>
        </div>
    </div>
</div>
<script>
const POLL_INTERVAL=2000;
const FAST_POLL_INTERVAL=1000;
let promptTpsHistory=[];
let genTpsHistory=[];
const MAX_TPS_POINTS=60;
let hasActiveDownloads=false;
let logPanelOpen=true;
let lastLogEpoch=0;
let availableModelOptions=[];
let serverConfigState=null;
const STARTUP_ACCELERATORS=[
    {key: "cpu", label: "CPU", selectId: "startupDefaultCpu", statusId: "startupDefaultCpuStatus"},
    {key: "cuda", label: "CUDA", selectId: "startupDefaultCuda", statusId: "startupDefaultCudaStatus"},
    {key: "vulkan", label: "Vulkan", selectId: "startupDefaultVulkan", statusId: "startupDefaultVulkanStatus"}
];

function toggleLogPanel()
{
    logPanelOpen=!logPanelOpen;
    const panel=document.getElementById("logPanel");
    const toolbar=document.getElementById("logToolbar");
    const icon=document.getElementById("logCollapseIcon");

    if(logPanelOpen)
    {
        panel.classList.remove("collapsed");
        toolbar.style.display="flex";
        icon.classList.add("open");
    }
    else
    {
        panel.classList.add("collapsed");
        toolbar.style.display="none";
        icon.classList.remove("open");
    }
}

function logLevelClass(level)
{
    const map={"trace":"trace", "debug":"debug", "info":"info", "warning":"warning", "error":"error", "critical":"critical"};
    return "log-level-"+(map[level]||"info");
}

function formatLogTime(isoStr)
{
    if(!isoStr) return "";
    const d=new Date(isoStr);
    const h=String(d.getHours()).padStart(2, "0");
    const m=String(d.getMinutes()).padStart(2, "0");
    const s=String(d.getSeconds()).padStart(2, "0");
    const ms=String(d.getMilliseconds()).padStart(3, "0");
    return h+":"+m+":"+s+"."+ms;
}

function escapeHtml(text)
{
    const el=document.createElement("span");
    el.textContent=text;
    return el.innerHTML;
}

/// Replace an element's HTML only when it changed: an unchanged card keeps its
/// DOM, so a text selection in it survives the poll.
function setHtml(el, html)
{
    if(!el||el._renderedHtml===html) return;
    el.innerHTML=html;
    el._renderedHtml=html;
}

/// Set an element's text only when it changed (same reason as setHtml).
function setText(id, text)
{
    const el=typeof id==="string"?document.getElementById(id):id;
    text=String(text);
    if(el&&el.textContent!==text) el.textContent=text;
}

function encodeStartupModelValue(model, variant)
{
    return encodeURIComponent(JSON.stringify({model, variant: variant||""}));
}

function decodeStartupModelValue(value)
{
    if(!value) return {model: "", variant: ""};

    try
    {
        return JSON.parse(decodeURIComponent(value));
    }
    catch(e)
    {
        return {model: "", variant: ""};
    }
}

function formatStartupModelLabel(model, variant)
{
    return variant?`${model} (${variant})`:model;
}

function formatAcceleratorLabel(accelerator)
{
    const match=STARTUP_ACCELERATORS.find((item) => item.key===accelerator);
    if(match) return match.label;
    if(accelerator==="legacy") return "Legacy Default";
    return accelerator?accelerator.toUpperCase():"Unknown";
}

function buildAvailableModelOptions(models)
{
    const seen=new Set();
    const options=[];

    if(!models) return options;

    for(const model of models)
    {
        const modelName=model.model||"";
        const variant=model.variant||"";
        if(!modelName) continue;

        const key=modelName+"\u0000"+variant;
        if(seen.has(key)) continue;
        seen.add(key);

        options.push({
            model: modelName,
            variant,
            sortKey: modelName.toLowerCase()+"\u0000"+variant.toLowerCase(),
            label: formatStartupModelLabel(modelName, variant)
        });
    }

    options.sort((left, right) => left.sortKey.localeCompare(right.sortKey));
    return options;
}

function showStartupDefaultsMessage(text, state)
{
    const el=document.getElementById("startupDefaultsMessage");
    if(!el) return;

    el.textContent=text||"";
    el.className="settings-message";

    if(state==="error") el.classList.add("error");
    if(state==="success") el.classList.add("success");
}

function getStartupDefaultEntry(accelerator)
{
    if(!serverConfigState||!serverConfigState.startup_defaults)
    {
        return {model: "", variant: ""};
    }

    const entry=serverConfigState.startup_defaults[accelerator];
    return {
        model: entry&&entry.model?entry.model:"",
        variant: entry&&entry.variant?entry.variant:""
    };
}

function isAcceleratorDetected(accelerator)
{
    if(!serverConfigState||!serverConfigState.detected_accelerators)
    {
        return accelerator==="cpu";
    }

    return serverConfigState.detected_accelerators.includes(accelerator);
}

function renderStartupSettings()
{
    if(!serverConfigState)
    {
        showStartupDefaultsMessage("Loading startup defaults...", "");
        return;
    }

    const effective=serverConfigState.effective_startup_default||{};
    const effectiveLabel=document.getElementById("startupDefaultsEffective");
    if(effective.model)
    {
        effectiveLabel.textContent=`Next restart: ${formatAcceleratorLabel(effective.accelerator)} -> ${formatStartupModelLabel(effective.model, effective.variant||"")}`;
    }
    else
    {
        effectiveLabel.textContent="Next restart: no startup default configured";
    }

    for(const accelerator of STARTUP_ACCELERATORS)
    {
        const select=document.getElementById(accelerator.selectId);
        const status=document.getElementById(accelerator.statusId);
        const selectedEntry=getStartupDefaultEntry(accelerator.key);
        const selectedValue=selectedEntry.model?encodeStartupModelValue(selectedEntry.model, selectedEntry.variant):"";

        let html=`<option value=""${selectedValue?"":" selected"}>Do not auto-load</option>`;
        let hasSelected=!selectedValue;

        for(const option of availableModelOptions)
        {
            const value=encodeStartupModelValue(option.model, option.variant);
            const selected=value===selectedValue?" selected":"";
            if(selected) hasSelected=true;
            html+=`<option value="${value}"${selected}>${escapeHtml(option.label)}</option>`;
        }

        if(selectedValue&&!hasSelected)
        {
            html+=`<option value="${selectedValue}" selected>${escapeHtml(formatStartupModelLabel(selectedEntry.model, selectedEntry.variant)+(availableModelOptions.length?" [missing from catalog]":""))}</option>`;
        }

        select.innerHTML=html;
        status.textContent=isAcceleratorDetected(accelerator.key)?"Detected":"Not detected";
    }

    const saveButton=document.getElementById("saveStartupDefaultsBtn");
    saveButton.disabled=!serverConfigState;
}

async function loadStartupSettings()
{
    const [modelsResponse, configResponse]=await Promise.all([
        fetchJson("/api/models"),
        fetchJson("/api/server/config")
    ]);

    if(modelsResponse&&modelsResponse.models)
    {
        availableModelOptions=buildAvailableModelOptions(modelsResponse.models);
    }

    if(configResponse)
    {
        serverConfigState=configResponse;
    }

    renderStartupSettings();
}

async function saveStartupDefaults()
{
    const saveButton=document.getElementById("saveStartupDefaultsBtn");
    const startupDefaults={};

    for(const accelerator of STARTUP_ACCELERATORS)
    {
        const value=decodeStartupModelValue(document.getElementById(accelerator.selectId).value);
        startupDefaults[accelerator.key]={
            model: value.model||"",
            variant: value.variant||""
        };
    }

    saveButton.disabled=true;
    showStartupDefaultsMessage("Saving startup defaults...", "");

    try
    {
        const response=await fetch("/api/server/config", {
            method: "PUT",
            headers: {"Content-Type": "application/json"},
            body: JSON.stringify({startup_defaults: startupDefaults})
        });
        const data=await response.json();

        if(!response.ok)
        {
            showStartupDefaultsMessage(data.error?.message||"Failed to save startup defaults.", "error");
            return;
        }

        serverConfigState=data;
        renderStartupSettings();
        showStartupDefaultsMessage("Startup defaults saved. They will be used on the next server restart.", "success");
    }
    catch(e)
    {
        console.error("Saving startup defaults failed:", e);
        showStartupDefaultsMessage("Failed to save startup defaults.", "error");
    }
    finally
    {
        saveButton.disabled=false;
    }
}

async function refreshLogs(force)
{
    if(!logPanelOpen) return;

    const autoScroll=document.getElementById("logAutoScroll").checked;

    // When live mode is off, freeze the view entirely so the user
    // can select and copy text without the DOM changing underneath.
    // A forced refresh (filter change, re-enabling live) always runs.
    if(!autoScroll&&!force) return;

    const level=document.getElementById("logLevelFilter").value;
    let url="/api/logs?count=200";
    if(level) url+="&level="+encodeURIComponent(level);

    const data=await fetchJson(url);
    if(!data||!data.logs) return;

    const panel=document.getElementById("logPanel");
    const keys=data.logs.map(logKey);

    if(data.logs.length===0)
    {
        setHtml(panel, '<div class="log-entry" style="color:#666;">No log entries</div>');
        renderedLogKeys=[];
        return;
    }

    // Append only lines newer than the last one shown, so the lines already on
    // screen (and any selection in them) stay put; rebuild only when the
    // window no longer overlaps (filter change, burst of >200 lines).
    const last=renderedLogKeys.length?renderedLogKeys[renderedLogKeys.length-1]:null;
    const overlap=(!force&&last!==null)?keys.lastIndexOf(last):-1;

    if(overlap<0)
    {
        panel.innerHTML=data.logs.map(logEntryHtml).join("");
        panel._renderedHtml=undefined;
    }
    else
    {
        const fresh=data.logs.slice(overlap+1);
        if(fresh.length===0) return;
        panel.insertAdjacentHTML("beforeend", fresh.map(logEntryHtml).join(""));
        while(panel.children.length>data.logs.length) panel.removeChild(panel.firstElementChild);
    }

    renderedLogKeys=keys;
    panel.scrollTop=panel.scrollHeight;
}

let renderedLogKeys=[];

function logKey(entry)
{
    return entry.timestamp+"|"+entry.level+"|"+entry.message;
}

function logEntryHtml(entry)
{
    const lvl=entry.level||"info";
    return `<div class="log-entry"><span class="log-ts">${formatLogTime(entry.timestamp)}</span><span class="log-level ${logLevelClass(lvl)}">${lvl.toUpperCase().padEnd(8)}</span><span class="log-msg">${escapeHtml(entry.message)}</span></div>`;
}

function formatMb(mb)
{
    if(mb>=1024) return (mb/1024).toFixed(1)+" GB";
    return mb+" MB";
}

function stateClass(state)
{
    const map={"Loaded":"loaded", "Ready":"ready", "Unloaded":"unloaded", "Downloading":"downloading", "Unloading":"unloaded", "Loading":"downloading"};
    return "badge-"+(map[state]||"unloaded");
}

async function fetchJson(url)
{
    try
    {
        const resp=await fetch(url);
        if(!resp.ok) return null;
        return await resp.json();
    }
    catch(e)
    {
        return null;
    }
}

async function modelAction(name, action)
{
    try
    {
        const resp=await fetch("/api/models/"+encodeURIComponent(name)+"/"+action, {method: "POST"});
        if(!resp.ok)
        {
            const data=await resp.json().catch(() => ({}));
            alert((data.error&&data.error.message)||(action+" failed (HTTP "+resp.status+")"));
        }
        await refresh();
    }
    catch(e)
    {
        console.error("Action failed:", e);
    }
}

async function promptVramOverride(gpuIndex, currentMb)
{
    const input=prompt("Enter VRAM override in MB for GPU "+gpuIndex+" (current: "+currentMb+" MB):", currentMb);

    if(input===null) return;

    const vramMb=parseInt(input, 10);

    if(isNaN(vramMb)||vramMb<=0)
    {
        alert("Invalid value. Please enter a positive integer in MB.");
        return;
    }

    try
    {
        const res=await fetch("/api/hardware/vram-override", {
            method: "POST",
            headers: {"Content-Type": "application/json"},
            body: JSON.stringify({gpu_index: gpuIndex, vram_mb: vramMb})
        });

        if(!res.ok)
        {
            const err=await res.json();
            alert("Failed: "+(err.error||"Unknown error"));
            return;
        }
        await refresh();
    }
    catch(e)
    {
        console.error("VRAM override failed:", e);
    }
}

async function clearVramOverride(gpuIndex)
{
    try
    {
        const res=await fetch("/api/hardware/vram-override/"+gpuIndex, {method: "DELETE"});

        if(!res.ok)
        {
            const err=await res.json();
            alert("Failed: "+(err.error||"Unknown error"));
            return;
        }
        await refresh();
    }
    catch(e)
    {
        console.error("Clear VRAM override failed:", e);
    }
}

function updateTpsChart()
{
    const promptLine=document.getElementById("promptChart");
    const genLine=document.getElementById("genChart");
    const grid=document.getElementById("chartGrid");
    const yLabelsL=document.getElementById("chartYLabelsLeft");
    const yLabelsR=document.getElementById("chartYLabelsRight");

    const nPoints=Math.max(promptTpsHistory.length, genTpsHistory.length);

    if(nPoints<2)
    {
        promptLine.setAttribute("points", "");
        genLine.setAttribute("points", "");
        return;
    }

    const w=430, h=120, padL=32, padR=32, padT=5, padB=5;

    const maxPrompt=Math.max(...promptTpsHistory, 1);
    const maxGen=Math.max(...genTpsHistory, 1);
    const niceMaxPrompt=niceNum(maxPrompt);
    const niceMaxGen=niceNum(maxGen);

    function buildPoints(data, niceMax)
    {
        let pts=[];
        for(let i=0; i<data.length; i++)
        {
            const x=padL+(i/(Math.max(data.length-1, 1)))*(w-padL-padR);
            const y=h-padB-(data[i]/niceMax)*(h-padT-padB);
            pts.push(x.toFixed(1)+","+y.toFixed(1));
        }
        return pts.join(" ");
    }

    promptLine.setAttribute("points", buildPoints(promptTpsHistory, niceMaxPrompt));
    genLine.setAttribute("points", buildPoints(genTpsHistory, niceMaxGen));

    // Grid lines (based on prompt/left axis)
    let gridHtml="", labelsLeft="", labelsRight="";
    const steps=4;

    for(let i=0; i<=steps; i++)
    {
        const y=padT+i*((h-padT-padB)/steps);
        const promptVal=((niceMaxPrompt*(steps-i)/steps)).toFixed(0);
        const genVal=((niceMaxGen*(steps-i)/steps)).toFixed(0);
        gridHtml+=`<line x1="${padL}" y1="${y}" x2="${w-padR}" y2="${y}"/>`;
        labelsLeft+=`<text class="chart-label" x="${padL-4}" y="${y+3}" text-anchor="end" fill="#4caf50">${promptVal}</text>`;
        labelsRight+=`<text class="chart-label" x="${w-padR+4}" y="${y+3}" text-anchor="start" fill="#f0c040">${genVal}</text>`;
    }
    setHtml(grid, gridHtml);
    setHtml(yLabelsL, labelsLeft);
    setHtml(yLabelsR, labelsRight);
}

function niceNum(val)
{
    if(val<=0) return 1;
    const exp=Math.floor(Math.log10(val));
    const frac=val/Math.pow(10, exp);
    let nice;

    if(frac<=1.5) nice=1.5;
    else if(frac<=2) nice=2;
    else if(frac<=3) nice=3;
    else if(frac<=5) nice=5;
    else nice=10;

    return nice*Math.pow(10, exp);
}

function buildHeapTooltip(gpu)
{
    const heaps=gpu.memory_heaps;

    if(!heaps||heaps.length===0) return "";

    let lines=[];

    if(gpu.has_memory_budget)
    {
        lines.push("<b>Vulkan Memory Heaps (VK_EXT_memory_budget)</b>");
        for(const h of heaps)
        {
            const tag=h.device_local?"DEVICE_LOCAL":"host";
            const avail=h.budget_mb-h.usage_mb;
            lines.push(`Heap ${h.index} [${tag}]: size ${formatMb(h.size_mb)}, budget ${formatMb(h.budget_mb)}, used ${formatMb(h.usage_mb)}, avail ${formatMb(avail>0?avail:0)}`);
        }
    }
    else
    {
        lines.push("<b>Vulkan Memory Heaps</b>");
        for(const h of heaps)
        {
            const tag=h.device_local?"DEVICE_LOCAL":"host";
            lines.push(`Heap ${h.index} [${tag}]: size ${formatMb(h.size_mb)}`);
        }
        lines.push("<i>VK_EXT_memory_budget not available</i>");
    }

    return lines.join("<br>");
}

function renderGpus(gpus, models)
{
    const el=document.getElementById("gpuList");

    if(!gpus||gpus.length===0)
    {
        setHtml(el, '<span style="color:#666;">No GPUs detected</span>');
        return;
    }

    // Build per-GPU model assignments from loaded models
    const gpuModels={};
    if(models&&models.length>0)
    {
        for(const m of models)
        {
            if(m.state!=="Loaded") continue;
            const indices=m.gpu_indices||[];
            const perGpu=m.per_gpu_vram_mb||{};

            for(const idx of indices)
            {
                if(!gpuModels[idx]) gpuModels[idx]=[];
                const vram=perGpu[String(idx)]||m.estimated_vram_mb||0;
                gpuModels[idx].push({name:m.model, vram:vram});
            }
        }
    }

    let html="";
    for(const gpu of gpus)
    {
        const usedVram=gpu.vram_total_mb-gpu.vram_free_mb;
        const vramPct=gpu.vram_total_mb>0?(usedVram/gpu.vram_total_mb*100):0;
        const utilPct=gpu.utilization_percent||0;

        let memLabel="VRAM";
        let memTotal=gpu.vram_total_mb;
        let memUsed=usedVram;
        let memPct=vramPct;

        if(gpu.unified_memory&&gpu.gpu_accessible_ram_mb>0)
        {
            memLabel="GPU Memory (unified)";
            memTotal=gpu.gpu_accessible_ram_mb;
            const memFree=gpu.gpu_accessible_ram_free_mb||0;
            memUsed=memTotal-memFree;
            memPct=memTotal>0?(memUsed/memTotal*100):0;
        }

        const hasUtilData=(gpu.backend==="CUDA");
        let utilHtml;

        if(hasUtilData)
        {
            utilHtml=`<div class="gpu-label"><span>Utilization</span><span>${utilPct.toFixed(0)}%</span></div>
            <div class="gpu-bar"><div class="gpu-bar-fill gpu-bar-util" style="width:${utilPct.toFixed(1)}%"></div></div>`;
        }
        else
        {
            utilHtml=`<div class="gpu-label"><span>Utilization</span><span style="color:#555;">N/A (${gpu.backend})</span></div>`;
        }

        const tooltip=buildHeapTooltip(gpu);
        let memSpan;

        if(tooltip)
        {
            memSpan=`<span class="heap-tooltip-wrap">${memLabel}: ${formatMb(memUsed)} / ${formatMb(memTotal)}<span class="heap-tooltip">${tooltip}</span></span>`;
        }
        else
        {
            memSpan=`<span>${memLabel}: ${formatMb(memUsed)} / ${formatMb(memTotal)}</span>`;
        }

        const overrideTag=gpu.vram_overridden?` <span style="color:#f0a;font-size:0.8em;" title="VRAM overridden by user">⚙ Override</span>`:"";
        const overrideBtn=`<button class="btn" style="font-size:0.7em;padding:2px 6px;margin-left:6px;" onclick="promptVramOverride(${gpu.index}, ${memTotal})" title="Override reported VRAM">✏</button>`;
        const clearBtn=gpu.vram_overridden?`<button class="btn btn-danger" style="font-size:0.7em;padding:2px 6px;margin-left:2px;" onclick="clearVramOverride(${gpu.index})" title="Clear VRAM override">✕</button>`:"";

        // Show models loaded on this GPU
        let modelsHtml="";
        const assignedModels=gpuModels[gpu.index]||[];
        if(assignedModels.length>0)
        {
            const modelTags=assignedModels.map(m=>
                `<span style="display:inline-block;background:#2a2d40;border:1px solid #444;border-radius:4px;padding:1px 6px;margin:2px 2px 0 0;font-size:0.8em;">${m.name} <span style="color:#7c8aff;">${m.vram}MB</span></span>`
            ).join("");
            modelsHtml=`<div style="margin-top:4px;">${modelTags}</div>`;
        }

        html+=`<div class="gpu-row">
            <div class="gpu-label"><span>${gpu.name} (${gpu.backend})${gpu.unified_memory?" ⚡ Unified":""}${overrideTag}${overrideBtn}${clearBtn}</span>${memSpan}</div>
            <div class="gpu-bar"><div class="gpu-bar-fill gpu-bar-vram" style="width:${memPct.toFixed(1)}%"></div></div>
            ${utilHtml}
            ${modelsHtml}
        </div>`;
    }
    setHtml(el, html);
}

function renderModels(models)
{
    const el=document.getElementById("modelTable");

    if(!models||models.length===0)
    {
        setHtml(el, '<tr><td colspan="10" style="color:#666;text-align:center;">No models loaded</td></tr>');
        return;
    }

    let html="";
    for(const m of models)
    {
        const actions=[];
        if(m.state==="Loaded"&&!m.locked) actions.push(`<button class="btn btn-danger" onclick="modelAction('${m.model}','unload')">Unload</button>`);
        if(m.state==="Ready"||m.state==="Unloaded") actions.push(`<button class="btn" onclick="modelAction('${m.model}','load')">Load</button>`);
        if(!m.pinned) actions.push(`<button class="btn" onclick="modelAction('${m.model}','pin')">Pin</button>`);
        else actions.push(`<button class="btn" onclick="modelAction('${m.model}','unpin')">Unpin</button>`);
        if(m.locked) actions.push(`<button class="btn" onclick="modelAction('${m.model}','unlock')">Unlock</button>`);
        else if(m.state==="Loaded") actions.push(`<button class="btn" title="Keep it loaded: unload, eviction and reloads are refused, and models that do not fit beside it fail" onclick="modelAction('${m.model}','lock')">Lock</button>`);

        const ctxDisplay=m.context_size? m.context_size.toLocaleString() : "-";
        const maxCtxDisplay=m.max_context_size? m.max_context_size.toLocaleString() : "-";

        let gpuDisplay="-";
        if(m.gpu_indices&&m.gpu_indices.length>0)
        {
            gpuDisplay=m.gpu_indices.join(", ");
        }

        let vramDisplay=`${m.estimated_vram_mb||m.vram_usage_mb||0}`;

        // Show device allocation breakdown if available
        if(m.device_allocations&&Object.keys(m.device_allocations).length>0)
        {
            let allocHtml='<div style="margin-top:4px;font-size:0.82em;color:#aaa;">';
            for(const [devKey,alloc] of Object.entries(m.device_allocations))
            {
                const devName=alloc.device_name||devKey;
                allocHtml+=`<div style="margin-bottom:2px;"><span style="color:#64b5f6;">${devName}</span>: `
                    +`Model ${alloc.model_buffer_mb||0} MB`
                    +` | KV ${alloc.kv_cache_buffer_mb||0} MB`
                    +` | Compute ${alloc.compute_buffer_mb||0} MB`
                    +` | <b>${alloc.total_mb||0} MB total</b></div>`;
            }
            if(m.cpu_mapped_buffer_mb&&m.cpu_mapped_buffer_mb>0)
            {
                allocHtml+=`<div style="margin-bottom:2px;"><span style="color:#ffb74d;">CPU</span>: ${m.cpu_mapped_buffer_mb} MB mapped</div>`;
            }
            if(m.graph_splits&&m.graph_splits>1)
            {
                allocHtml+=`<div style="color:#ce93d8;">Graph splits: ${m.graph_splits}</div>`;
            }
            allocHtml+='</div>';
            vramDisplay+=allocHtml;
        }
        else if(m.per_gpu_vram_mb&&Object.keys(m.per_gpu_vram_mb).length>1)
        {
            const parts=Object.entries(m.per_gpu_vram_mb).map(([k,v])=>`GPU${k}:${v}`);
            vramDisplay+=` <span style="color:#888;font-size:0.85em;">(${parts.join(", ")})</span>`;
        }

        html+=`<tr>
            <td>${m.model}</td>
            <td>${m.variant||"-"}</td>
            <td><span class="badge ${stateClass(m.state)}">${m.state}</span></td>
            <td>${ctxDisplay}</td>
            <td>${maxCtxDisplay}</td>
            <td>${gpuDisplay}</td>
            <td>${vramDisplay}</td>
            <td>${m.ram_usage_mb||0}</td>
            <td>${[m.pinned?"Pinned":"", m.locked?"Locked":""].filter(Boolean).join(", ")||"No"}</td>
            <td>${actions.join("")}</td>
        </tr>`;
    }
    setHtml(el, html);
}

function formatElapsedMs(ms)
{
    if(ms<1000) return ms.toFixed(0)+"ms";
    if(ms<60000) return (ms/1000).toFixed(1)+"s";
    const seconds=Math.round(ms/1000);
    return Math.floor(seconds/60)+"m "+(seconds%60)+"s";
}

function renderInferences(history)
{
    const el=document.getElementById("inferenceTable");

    if(!history||history.length===0)
    {
        setHtml(el, '<tr><td colspan="10" style="color:#666;text-align:center;">No recent inferences</td></tr>');
        return;
    }

    const recent=history.slice(-10).reverse();
    let html="";
    for(const s of recent)
    {
        const promptTps=s.prompt_tokens_per_second||0;
        const genTps=s.generation_tokens_per_second||0;
        const jobId=s.job_id||"—";
        const statusBadge=s.cancelled
            ?'<span class="badge badge-error">Cancelled</span>'
            :'<span class="badge badge-loaded">Complete</span>';

        html+=`<tr>
            <td>#${jobId}</td>
            <td>${statusBadge}</td>
            <td>${s.model}</td>
            <td>${promptTps.toFixed(1)}</td>
            <td>${genTps.toFixed(1)}</td>
            <td>${s.prompt_tokens}</td>
            <td>${s.completion_tokens}</td>
            <td>${formatElapsedMs(s.latency_ms||0)}</td>
            <td title="prompt ${formatElapsedMs(s.prompt_time_ms||0)}, generation ${formatElapsedMs(s.generation_time_ms||0)}">${formatElapsedMs(s.total_time_ms||0)}</td>
            <td>${formatElapsedMs((s.latency_ms||0)+(s.total_time_ms||0))}</td>
        </tr>`;
    }
    setHtml(el, html);
}

function renderSwaps(swaps)
{
    const el=document.getElementById("swapTable");

    if(!swaps||swaps.length===0)
    {
        setHtml(el, '<tr><td colspan="3" style="color:#666;text-align:center;">No recent swaps</td></tr>');
        return;
    }

    const recent=swaps.slice(-10).reverse();
    let html="";
    for(const s of recent)
    {
        html+=`<tr>
            <td>${s.from||"-"}</td>
            <td>${s.to}</td>
            <td>${s.time_ms.toFixed(1)}</td>
        </tr>`;
    }
    setHtml(el, html);
}

function formatBytesJs(bytes)
{
    if(bytes>=1073741824) return (bytes/1073741824).toFixed(1)+" GB";
    if(bytes>=1048576) return (bytes/1048576).toFixed(1)+" MB";
    return bytes+" B";
}

function formatDate(isoStr)
{
    if(!isoStr) return "-";
    const d=new Date(isoStr);
    return d.toLocaleDateString();
}

function daysSince(isoStr)
{
    if(!isoStr) return 999;
    const d=new Date(isoStr);
    const now=new Date();
    return Math.floor((now-d)/(1000*60*60*24));
}

function rowAgeClass(lastUsed)
{
    const days=daysSince(lastUsed);
    if(days>30) return "row-old";
    if(days>14) return "row-stale";
    return "row-fresh";
}

async function toggleHotReady(name, variant, currentlyHotReady)
{
    const method=currentlyHotReady?"DELETE":"POST";
    const url="/api/models/"+encodeURIComponent(name)+"/variants/"+encodeURIComponent(variant)+"/hot-ready";
    await fetch(url, {method});
}

async function toggleProtected(name, variant, currentlyProtected)
{
    const method=currentlyProtected?"DELETE":"POST";
    const url="/api/models/"+encodeURIComponent(name)+"/variants/"+encodeURIComponent(variant)+"/protected";
    await fetch(url, {method});
}

function renderDownloadProgress(downloads)
{
    const el=document.getElementById("downloadProgressSection");
    if(!downloads||downloads.length===0)
    {
        setHtml(el, "");
        hasActiveDownloads=false;
        return;
    }

    hasActiveDownloads=true;
    let html="";
    for(const dl of downloads)
    {
        const pct=dl.percent_complete||0;
        const downloaded=dl.bytes_downloaded||0;
        const total=dl.total_bytes||0;
        const speed=dl.speed_mbps||0;
        const eta=dl.eta_seconds||0;

        html+=`<div style="padding:6px 0;border-bottom:1px solid #1f2230;">
            <span style="font-weight:500;">${dl.model}</span>
            <span style="color:#888;margin-left:4px;">${dl.variant||""}</span>
            <span class="badge badge-downloading" style="margin-left:8px;">Downloading</span>
            <div style="margin-top:4px;">
                <div class="progress-inline"><div class="progress-inline-fill" style="width:${pct.toFixed(1)}%"></div></div>
                <span style="font-size:12px;color:#ccc;">${pct.toFixed(1)}%</span>
                ${total>0?`<span style="font-size:12px;color:#888;margin-left:8px;">${formatBytesJs(downloaded)} / ${formatBytesJs(total)}</span>`:""}
                ${speed>0?`<span style="font-size:12px;color:#888;margin-left:8px;">${speed.toFixed(1)} MB/s</span>`:""}
                ${eta>0?`<span style="font-size:12px;color:#888;margin-left:8px;">~${eta}s left</span>`:""}
            </div>
        </div>`;
    }
    setHtml(el, html);
}

let computePaused=false;

function formatPauseDuration(seconds)
{
    if(seconds<60) return seconds+"s";
    const m=Math.floor(seconds/60);
    if(m<60) return m+"m "+(seconds%60)+"s";
    return Math.floor(m/60)+"h "+(m%60)+"m";
}

function renderComputePause(compute)
{
    computePaused=!!(compute&&compute.paused);
    document.getElementById("pauseBanner").classList.toggle("active", computePaused);
    if(!computePaused) return;

    setText("pauseReason", compute.reason||"local compute is held");
    setText("pauseDuration",
        compute.paused_seconds!==undefined?"(for "+formatPauseDuration(compute.paused_seconds)+")":"");
}

function formatJobMetric(value, elapsed=false)
{
    if(typeof value!=="number" || !Number.isFinite(value) || value<0)
        return "—";
    return elapsed?formatElapsedMs(value):value.toFixed(1);
}

function renderActiveRequests(activeJobs)
{
    const el=document.getElementById("activeRequestTable");

    if(!activeJobs||activeJobs.length===0)
    {
        setHtml(el, '<tr><td colspan="9" style="color:#666;text-align:center;">No active requests</td></tr>');
        return;
    }

    let html="";
    for(const j of activeJobs)
    {
        let stageBadge;
        switch(j.stage)
        {
            case "queued":     stageBadge='<span class="badge badge-cooldown">Queued</span>'; break;
            case "tokenizing": stageBadge='<span class="badge badge-downloading">Tokenizing</span>'; break;
            case "waiting":    stageBadge='<span class="badge badge-cooldown">Waiting</span>'; break;
            case "inferring":  stageBadge='<span class="badge badge-loaded">Inferring</span>'; break;
            default:           stageBadge='<span class="badge">' + j.stage + '</span>';
        }
        if(computePaused)
            stageBadge='<span class="badge badge-paused" title="'+escapeHtml(j.stage)+', held by lock">Paused</span>';

        const elapsed=(j.elapsed_ms/1000).toFixed(1);
        const promptToks=j.prompt_tokens||0;
        const compToks=j.completion_tokens||0;

        html+=`<tr>
            <td>#${j.id}</td>
            <td>${j.model}</td>
            <td>${stageBadge}</td>
            <td>${promptToks.toLocaleString()}</td>
            <td>${compToks.toLocaleString()}</td>
            <td>${formatJobMetric(j.prompt_tokens_per_second)}</td>
            <td>${formatJobMetric(j.generation_tokens_per_second)}</td>
            <td>${formatJobMetric(j.latency_ms, true)}</td>
            <td>${elapsed}s</td>
        </tr>`;
    }
    setHtml(el, html);
}

async function refreshDownloads()
{
    const downloads=await fetchJson("/api/downloads");

    if(downloads&&downloads.downloads) renderDownloadProgress(downloads.downloads);
    else renderDownloadProgress([]);
}

async function refresh()
{
    const [stats, history, swaps, hw, schedulerJobs]=await Promise.all([
        fetchJson("/api/stats"),
        fetchJson("/api/stats/history?minutes=5"),
        fetchJson("/api/stats/swaps"),
        fetchJson("/api/hardware"),
        fetchJson("/api/scheduler/jobs")
    ]);

    const dot=document.getElementById("statusDot");
    const statusText=document.getElementById("statusText");

    if(!stats)
    {
        dot.style.background="#ff4444";
        setText(statusText, "Disconnected");
        return;
    }

    renderComputePause(stats.compute);
    dot.style.background=computePaused?"#ffb74d":"#4caf50";
    setText(statusText, computePaused?"Connected \u2014 inference paused":"Connected");

    // Performance card
    setText("avgPromptTps", (stats.avg_prompt_tokens_per_second||0).toFixed(1)+" t/s");
    setText("avgGenTps", (stats.avg_generation_tokens_per_second||0).toFixed(1)+" t/s");
    setText("activeReqs", stats.active_requests||0);
    setText("totalInferences", history?history.length:0);
    setText("totalSwaps", swaps?swaps.length:0);

    // System memory card
    if(stats.hardware)
    {
        setText("totalRam", formatMb(stats.hardware.total_ram_mb));
        setText("freeRam", formatMb(stats.hardware.free_ram_mb));
        setText("cpuCores", stats.hardware.cpu_cores);
        setText("cpuUsage", stats.hardware.cpu_utilization_percent.toFixed(1)+"%");
        document.getElementById("cpuBar").style.width=stats.hardware.cpu_utilization_percent.toFixed(1)+"%";
    }

    // TPS chart — show 0 when no active inference (avoid stale rolling averages)
    {
        const idle=(stats.active_requests||0)===0;
        promptTpsHistory.push(idle?0:(stats.avg_prompt_tokens_per_second||0));
        genTpsHistory.push(idle?0:(stats.avg_generation_tokens_per_second||0));
        if(promptTpsHistory.length>MAX_TPS_POINTS) promptTpsHistory.shift();
        if(genTpsHistory.length>MAX_TPS_POINTS) genTpsHistory.shift();
        updateTpsChart();
    }

    // GPUs
    if(hw&&hw.gpus) renderGpus(hw.gpus, stats.models||[]);
    else if(stats.hardware&&stats.hardware.gpus) renderGpus(stats.hardware.gpus, stats.models||[]);

    // Models
    if(stats.models) renderModels(stats.models);

    // Inference history
    if(history) renderInferences(history);

    // Active requests summary
    renderActiveRequests(schedulerJobs);

    // Swaps
    if(swaps) renderSwaps(swaps);

    // Active downloads
    refreshDownloads();
}

function versionBadgeText(data)
{
    let text="v"+data.version;
    if(data.build&&data.buildTime)
    {
        const built=new Date(data.buildTime);
        if(!isNaN(built))
            text+=" \u00b7 built "+built.toLocaleString([], {month: "short", day: "numeric", hour: "2-digit", minute: "2-digit"});
    }
    return text;
}

function setVersionBadge(data)
{
    const badge=document.getElementById("versionBadge");
    setText(badge, versionBadgeText(data));
    badge.title=data.buildTime?"Built "+data.buildTime:"";
}

async function loadVersion()
{
    const data=await fetchJson("/api/version");
    if(data)
    {
        setVersionBadge(data);
        if(data.llamaCppBuild)
        {
            setText("llamaBadge", "llama.cpp "+data.llamaCppBuild);
        }
    }
}

loadVersion();
setInterval(loadVersion, 15000);
refresh();
refreshLogs();
setInterval(refresh, POLL_INTERVAL);
setInterval(refreshLogs, POLL_INTERVAL);
</script>
</body>
</html>)HTML";

const std::string DASHBOARD_STORAGE_HTML=R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>ArbiterAI — Downloaded Models</title>
<style>
*
{
    margin: 0;
    padding: 0;
    box-sizing: border-box;
}
body
{
    font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif;
    background: #0f1117;
    color: #e0e0e0;
    line-height: 1.6;
}
.header
{
    background: #1a1d27;
    border-bottom: 1px solid #2a2d3a;
    padding: 16px 24px;
    display: flex;
    align-items: center;
    justify-content: space-between;
}
.header h1
{
    font-size: 20px;
    color: #7c8aff;
}
.header .status
{
    font-size: 13px;
    color: #888;
}
.header .status .dot
{
    display: inline-block;
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: #4caf50;
    margin-right: 6px;
    vertical-align: middle;
}
.version-badge
{
    font-size: 12px;
    color: #888;
    background: #2a2d3a;
    padding: 2px 8px;
    border-radius: 4px;
    margin-left: 8px;
    font-weight: normal;
    vertical-align: middle;
}
.back-link
{
    color: #7c8aff;
    text-decoration: none;
    font-size: 13px;
    margin-right: 16px;
}
.back-link:hover
{
    text-decoration: underline;
}
.container
{
    max-width: 1400px;
    margin: 0 auto;
    padding: 20px 24px;
}
.card
{
    background: #1a1d27;
    border: 1px solid #2a2d3a;
    border-radius: 8px;
    padding: 16px;
    margin-bottom: 20px;
}
.card h2
{
    font-size: 14px;
    color: #888;
    text-transform: uppercase;
    letter-spacing: 0.5px;
    margin-bottom: 12px;
}
table
{
    width: 100%;
    border-collapse: collapse;
    font-size: 13px;
}
th
{
    text-align: left;
    padding: 8px 10px;
    color: #888;
    font-weight: 500;
    border-bottom: 1px solid #2a2d3a;
}
td
{
    padding: 8px 10px;
    border-bottom: 1px solid #1f2230;
}
.badge
{
    display: inline-block;
    padding: 2px 8px;
    border-radius: 4px;
    font-size: 11px;
    font-weight: 600;
    text-transform: uppercase;
}
.badge-loaded
{
    background: #1b3a2a;
    color: #4caf50;
}
.badge-ready
{
    background: #2a3040;
    color: #7c8aff;
}
.badge-unloaded
{
    background: #2a2020;
    color: #888;
}
.badge-downloading
{
    background: #2a2a10;
    color: #f0c040;
}
.badge-cooldown
{
    background: #1a2a3a;
    color: #64b5f6;
}
.badge-error
{
    background: #3a1a1a;
    color: #ef5350;
}
.btn
{
    padding: 4px 12px;
    border: 1px solid #2a2d3a;
    background: #1a1d27;
    color: #ccc;
    border-radius: 4px;
    cursor: pointer;
    font-size: 12px;
    margin-right: 4px;
}
.btn:hover
{
    background: #252838;
    color: #fff;
}
.btn-danger
{
    border-color: #5a2020;
}
.btn-danger:hover
{
    background: #3a1515;
    color: #ff6060;
}
.btn-disabled
{
    opacity: 0.4;
    cursor: not-allowed;
}
.btn-toggle
{
    padding: 2px 8px;
    font-size: 11px;
}
.btn-toggle.active
{
    background: #1b3a2a;
    border-color: #4caf50;
    color: #4caf50;
}
.storage-bar-outer
{
    background: #1f2230;
    border-radius: 4px;
    height: 24px;
    margin: 8px 0;
    overflow: hidden;
    position: relative;
}
.storage-bar-fill
{
    height: 100%;
    border-radius: 4px;
    background: linear-gradient(90deg, #4a6cf7, #7c8aff);
    transition: width 0.5s ease;
}
.storage-bar-text
{
    position: absolute;
    top: 0;
    left: 0;
    right: 0;
    height: 100%;
    display: flex;
    align-items: center;
    justify-content: center;
    font-size: 12px;
    color: #e0e0e0;
    font-weight: 500;
}
.storage-info
{
    display: flex;
    justify-content: space-between;
    font-size: 12px;
    color: #888;
    margin-bottom: 4px;
}
.row-fresh
{
    border-left: 3px solid #4caf50;
}
.row-stale
{
    border-left: 3px solid #f0c040;
}
.row-old
{
    border-left: 3px solid #ff4444;
}
.progress-inline
{
    display: inline-block;
    width: 120px;
    height: 12px;
    background: #1f2230;
    border-radius: 3px;
    overflow: hidden;
    vertical-align: middle;
    margin-right: 6px;
}
.progress-inline-fill
{
    height: 100%;
    background: linear-gradient(90deg, #4a6cf7, #7c8aff);
    transition: width 0.3s ease;
}
.hf-lookup-row
{
    display: flex;
    gap: 8px;
    flex-wrap: wrap;
}
.hf-input, .hf-select
{
    border: 1px solid #2a2d3a;
    border-radius: 4px;
    background: #12141c;
    color: #e0e0e0;
    padding: 6px 10px;
    font-size: 13px;
}
.hf-input
{
    flex: 1 1 360px;
    min-width: 0;
}
.hf-input.short
{
    flex: 0 1 120px;
    width: 120px;
}
.hf-fields
{
    display: flex;
    gap: 14px;
    flex-wrap: wrap;
    margin: 12px 0;
}
.hf-field
{
    display: flex;
    flex-direction: column;
    gap: 4px;
    min-width: 0;
}
.hf-field.wide
{
    flex: 1 1 260px;
}
.hf-label
{
    font-size: 12px;
    color: #888;
}
.hf-summary
{
    color: #ccc;
    font-size: 13px;
    margin-top: 12px;
}
.hf-warning
{
    color: #f0c040;
    font-size: 12px;
    margin-top: 6px;
}
.hf-actions
{
    display: flex;
    gap: 8px;
    align-items: center;
    flex-wrap: wrap;
    margin-top: 12px;
}
.hf-message
{
    font-size: 12px;
    color: #888;
}
.hf-message.success
{
    color: #4caf50;
}
.hf-message.error
{
    color: #ef5350;
}
.btn-primary
{
    background: #2a3466;
    border-color: #4a6cf7;
    color: #eef2ff;
}
</style>
</head>
<body>
<div class="header">
    <div>
        <a href="/dashboard/classic" class="back-link">&larr; Dashboard</a>
        <span style="font-size:20px;color:#7c8aff;font-weight:600;">Downloaded Models</span>
        <span id="versionBadge" class="version-badge"></span>
    </div>
    <div class="status"><span class="dot" id="statusDot"></span><span id="statusText">Connected</span></div>
</div>
<div class="container">
    <div class="card">
        <h2>Storage</h2>
        <div id="storageBarSection">
            <div class="storage-info">
                <span id="storageUsedLabel">Used: -</span>
                <span id="storageLimitLabel">Limit: -</span>
            </div>
            <div class="storage-bar-outer">
                <div class="storage-bar-fill" id="storageBarFill" style="width:0%"></div>
                <div class="storage-bar-text" id="storageBarText">-</div>
            </div>
            <div class="storage-info">
                <span id="storageCleanupLabel">Auto-cleanup: -</span>
                <span id="storageCandidatesLabel"></span>
            </div>
        </div>
    </div>
    <div class="card">
        <h2>Add Model from Hugging Face</h2>
        <div class="hf-lookup-row">
            <input class="hf-input" id="hfRepo" placeholder="huggingface.co/owner/name-GGUF or owner/name" onkeydown="if(event.key==='Enter') hfLookup();">
            <button class="btn" id="hfLookupBtn" onclick="hfLookup()">Look up</button>
        </div>
        <div class="hf-message" id="hfMessage" style="margin-top:8px;"></div>
        <div id="hfResult" style="display:none;"></div>
    </div>
    <div id="downloadProgressCard"></div>
    <div class="card">
        <h2>Model Files</h2>
        <table>
            <thead>
                <tr>
                    <th>Model</th>
                    <th>Variant</th>
                    <th>Size</th>
                    <th>Downloaded</th>
                    <th>Last Used</th>
                    <th>Uses</th>
                    <th>State</th>
                    <th>Hot Ready</th>
                    <th>Protected</th>
                    <th>Actions</th>
                </tr>
            </thead>
            <tbody id="downloadedModelTable">
                <tr><td colspan="10" style="color:#666;text-align:center;">No downloaded models</td></tr>
            </tbody>
        </table>
    </div>
</div>
<script>
const POLL_INTERVAL=3000;

function formatBytesJs(bytes)
{
    if(bytes>=1073741824) return (bytes/1073741824).toFixed(1)+" GB";
    if(bytes>=1048576) return (bytes/1048576).toFixed(1)+" MB";
    return bytes+" B";
}

function formatDate(isoStr)
{
    if(!isoStr) return "-";
    const d=new Date(isoStr);
    return d.toLocaleDateString();
}

function daysSince(isoStr)
{
    if(!isoStr) return 999;
    const d=new Date(isoStr);
    const now=new Date();
    return Math.floor((now-d)/(1000*60*60*24));
}

function rowAgeClass(lastUsed)
{
    const days=daysSince(lastUsed);
    if(days>30) return "row-old";
    if(days>14) return "row-stale";
    return "row-fresh";
}

function stateClass(state)
{
    const map={"Loaded":"loaded", "Ready":"ready", "Unloaded":"unloaded", "Downloading":"downloading", "Unloading":"unloaded", "Loading":"downloading"};
    return "badge-"+(map[state]||"unloaded");
}

async function fetchJson(url)
{
    try
    {
        const resp=await fetch(url);
        if(!resp.ok) return null;
        return await resp.json();
    }
    catch(e)
    {
        return null;
    }
}

async function toggleHotReady(name, variant, currentlyHotReady)
{
    const method=currentlyHotReady?"DELETE":"POST";
    const url="/api/models/"+encodeURIComponent(name)+"/variants/"+encodeURIComponent(variant)+"/hot-ready";
    await fetch(url, {method});
    await refreshStorage();
}

async function toggleProtected(name, variant, currentlyProtected)
{
    const method=currentlyProtected?"DELETE":"POST";
    const url="/api/models/"+encodeURIComponent(name)+"/variants/"+encodeURIComponent(variant)+"/protected";
    await fetch(url, {method});
    await refreshStorage();
}

async function deleteModelFile(name, variant)
{
    if(!confirm("Delete "+name+" "+variant+"? This cannot be undone.")) return;
    const url="/api/models/"+encodeURIComponent(name)+"/files"+(variant?"?variant="+encodeURIComponent(variant):"");
    const resp=await fetch(url, {method:"DELETE"});
    if(resp.status===409)
    {
        const data=await resp.json();
        alert(data.error?.message||"Cannot delete: variant is guarded");
    }
    await refreshStorage();
}

function renderStorageBar(storage)
{
    if(!storage) return;

    const used=storage.used_by_models_bytes||0;
    const limit=storage.storage_limit_bytes;
    const free=storage.free_disk_bytes||0;
    const total=limit>0?limit:(used+free);
    const pct=total>0?(used/total*100):0;

    document.getElementById("storageUsedLabel").textContent="Used: "+formatBytesJs(used);
    document.getElementById("storageLimitLabel").textContent=limit>0?"Limit: "+formatBytesJs(limit):"Limit: All free space";
    document.getElementById("storageBarFill").style.width=pct.toFixed(1)+"%";
    document.getElementById("storageBarText").textContent=formatBytesJs(used)+" / "+formatBytesJs(total)+" ("+pct.toFixed(1)+"%)";
    document.getElementById("storageCleanupLabel").textContent="Auto-cleanup: "+(storage.cleanup_enabled?"ON":"OFF");
}

function renderDownloadProgress(downloads)
{
    const el=document.getElementById("downloadProgressCard");
    if(!downloads||downloads.length===0)
    {
        el.innerHTML="";
        return;
    }

    let html='<div class="card"><h2>Active Downloads</h2>';
    for(const dl of downloads)
    {
        const pct=dl.percent_complete||0;
        const downloaded=dl.bytes_downloaded||0;
        const total=dl.total_bytes||0;
        const speed=dl.speed_mbps||0;
        const eta=dl.eta_seconds||0;

        html+=`<div style="padding:6px 0;border-bottom:1px solid #1f2230;">
            <span style="font-weight:500;">${dl.model}</span>
            <span style="color:#888;margin-left:4px;">${dl.variant||""}</span>
            <span class="badge badge-downloading" style="margin-left:8px;">Downloading</span>
            <div style="margin-top:4px;">
                <div class="progress-inline"><div class="progress-inline-fill" style="width:${pct.toFixed(1)}%"></div></div>
                <span style="font-size:12px;color:#ccc;">${pct.toFixed(1)}%</span>
                ${total>0?`<span style="font-size:12px;color:#888;margin-left:8px;">${formatBytesJs(downloaded)} / ${formatBytesJs(total)}</span>`:""}
                ${speed>0?`<span style="font-size:12px;color:#888;margin-left:8px;">${speed.toFixed(1)} MB/s</span>`:""}
                ${eta>0?`<span style="font-size:12px;color:#888;margin-left:8px;">~${eta}s left</span>`:""}
            </div>
        </div>`;
    }
    html+="</div>";
    el.innerHTML=html;
}

function renderDownloadedModels(models)
{
    const el=document.getElementById("downloadedModelTable");

    if(!models||models.length===0)
    {
        el.innerHTML='<tr><td colspan="10" style="color:#666;text-align:center;">No downloaded models</td></tr>';
        return;
    }

    let html="";
    for(const m of models)
    {
        const ageClass=rowAgeClass(m.last_used_at);
        const guarded=m.hot_ready||m.protected;
        const hrClass=m.hot_ready?"btn-toggle active":"btn-toggle";
        const prClass=m.protected?"btn-toggle active":"btn-toggle";
        const deleteDisabled=guarded?"btn-disabled":"";
        const deleteTitle=guarded?"Clear hot_ready and protected first":"Delete model file";

        html+=`<tr class="${ageClass}">
            <td>${m.model}</td>
            <td>${m.variant||"-"}</td>
            <td>${m.file_size_display||formatBytesJs(m.file_size_bytes)}</td>
            <td>${formatDate(m.downloaded_at)}</td>
            <td>${formatDate(m.last_used_at)}</td>
            <td>${m.usage_count||0}</td>
            <td><span class="badge ${stateClass(m.runtime_state)}">${m.runtime_state||"Unloaded"}</span></td>
            <td><button class="btn ${hrClass}" onclick="toggleHotReady('${m.model}','${m.variant}',${m.hot_ready})">${m.hot_ready?"ON":"OFF"}</button></td>
            <td><button class="btn ${prClass}" onclick="toggleProtected('${m.model}','${m.variant}',${m.protected})">${m.protected?"ON":"OFF"}</button></td>
            <td><button class="btn btn-danger ${deleteDisabled}" title="${deleteTitle}" onclick="${guarded?"":`deleteModelFile('${m.model}','${m.variant}')`}" ${guarded?"disabled":""}>Delete</button></td>
        </tr>`;
    }
    el.innerHTML=html;
}

async function refreshStorage()
{
    const [storage, storageModels, downloads, cleanupPreview]=await Promise.all([
        fetchJson("/api/storage"),
        fetchJson("/api/storage/models"),
        fetchJson("/api/downloads"),
        fetchJson("/api/storage/cleanup/preview")
    ]);

    const dot=document.getElementById("statusDot");
    const statusText=document.getElementById("statusText");

    if(!storage)
    {
        dot.style.background="#ff4444";
        statusText.textContent="Disconnected";
    }
    else
    {
        dot.style.background="#4caf50";
        statusText.textContent="Connected";
    }

    renderStorageBar(storage);

    if(downloads&&downloads.downloads) renderDownloadProgress(downloads.downloads);
    else renderDownloadProgress([]);

    if(storageModels&&storageModels.models) renderDownloadedModels(storageModels.models);
    else renderDownloadedModels([]);

    if(cleanupPreview)
    {
        const count=cleanupPreview.candidate_count||0;
        document.getElementById("storageCandidatesLabel").textContent=count>0?count+" cleanup candidate"+(count>1?"s":""):"";
    }
}

// ── Add Model from Hugging Face ───────────────────────────

let hfRepoInfo=null;
let hfGpus=[];
let hfModelNames=new Set();
let hfPollTimer=null;

function hfEscape(text)
{
    const el=document.createElement('span');
    el.textContent=text==null?'':String(text);
    return el.innerHTML;
}

function hfFormatMb(mb)
{
    if(!mb||mb<=0) return '-';
    return mb>=1024?(mb/1024).toFixed(1)+' GB':mb.toFixed(0)+' MB';
}

function hfSetMessage(id, text, state)
{
    const el=document.getElementById(id);
    if(!el) return;
    el.textContent=text||'';
    el.className='hf-message'+(state?' '+state:'');
}

function hfFormatParams(count)
{
    if(!count) return '';
    return count>=1e9?(count/1e9).toFixed(count>=1e10?0:1)+'B params':(count/1e6).toFixed(0)+'M params';
}

async function hfLookup()
{
    const repo=document.getElementById('hfRepo').value.trim();
    if(!repo)
    {
        hfSetMessage('hfMessage', 'Enter a Hugging Face model repo.', 'error');
        return;
    }

    const btn=document.getElementById('hfLookupBtn');
    btn.disabled=true;
    hfSetMessage('hfMessage', 'Looking up '+repo+'...', '');
    document.getElementById('hfResult').style.display='none';

    try
    {
        const [resp, hardware, models]=await Promise.all([
            fetch('/api/huggingface/inspect?repo='+encodeURIComponent(repo)),
            fetchJson('/api/hardware'),
            fetchJson('/api/models')
        ]);
        const data=await resp.json();
        if(!resp.ok)
        {
            hfSetMessage('hfMessage', (data.error&&data.error.message)||('Lookup failed (HTTP '+resp.status+')'), 'error');
            return;
        }
        hfGpus=(hardware&&hardware.gpus)||[];
        hfModelNames=new Set(((models&&models.models)||[]).map(m=>m.model));
        hfRepoInfo=data;
        hfSetMessage('hfMessage', '', '');
        hfRenderResult();
    }
    catch(e)
    {
        hfSetMessage('hfMessage', 'Network error looking up the repo.', 'error');
    }
    finally
    {
        btn.disabled=false;
    }
}

function hfSelectedProjector()
{
    const el=document.getElementById('hfProjector');
    return el?el.value:'';
}

function hfSelectedKvType()
{
    const el=document.getElementById('hfKvType');
    return el?el.value:'f16';
}

function hfMinVram(variant)
{
    const info=hfRepoInfo;
    let mb=variant.min_vram_mb[hfSelectedKvType()];

    // min_vram_mb was computed with the default projector; adjust for the chosen one.
    const sizeOf=path=>{ const p=info.projectors.find(x=>x.path===path); return p?p.size_mb:0; };
    mb+=sizeOf(hfSelectedProjector())-sizeOf(info.default_projector);
    return mb;
}

/// Largest context on the best single GPU, or null if it fits on none.
function hfFit(variant)
{
    const info=hfRepoInfo;
    const kvPer1k=info.kv_mb_per_1k[hfSelectedKvType()];
    const minVram=hfMinVram(variant);

    let best=null;
    for(const gpu of hfGpus)
    {
        const total=gpu.vram_total_mb||0;
        if(total<minVram) continue;
        let ctx=info.context_length||4096;
        if(kvPer1k>0) ctx=Math.min(ctx, 4096+Math.floor((total-minVram)/kvPer1k)*1024);
        if(!best||ctx>best.ctx) best={gpu, ctx};
    }
    return best;
}

function hfRenderVariants()
{
    const info=hfRepoInfo;
    const checked=new Set([...document.querySelectorAll('.hf-variant:checked')].map(el=>el.dataset.quant));
    const firstRender=!document.querySelector('.hf-variant');

    const rows=info.variants.map((v, i)=>{
        const fit=hfFit(v);
        let fitText;
        if(fit)
            fitText='<span class="badge badge-loaded">'+hfEscape(fit.gpu.name)+'</span> up to '+Math.round(fit.ctx/1024)+'K context';
        else if(hfGpus.length)
            fitText='<span class="badge badge-error">too large</span>';
        else
            fitText='<span class="badge badge-unloaded">no GPU info</span>';

        const isChecked=firstRender?i===info.preselect:checked.has(v.quantization);
        return '<tr>'
            +'<td><input type="checkbox" class="hf-variant" data-quant="'+hfEscape(v.quantization)+'" id="hfVariant'+i+'"'+(isChecked?' checked':'')+'></td>'
            +'<td><label for="hfVariant'+i+'">'+hfEscape(v.quantization)+'</label></td>'
            +'<td>'+hfFormatMb(v.size_mb)+(v.files>1?' ('+v.files+' files)':'')+'</td>'
            +'<td>'+hfFormatMb(hfMinVram(v))+'</td>'
            +'<td>'+fitText+'</td>'
            +'</tr>';
    }).join('');
    document.getElementById('hfVariantRows').innerHTML=rows;
}

/// The largest variant that fits a GPU with 32K of f16 context to spare, else the largest that fits at all.
function hfPreselect(info)
{
    for(const headroom of [info.kv_mb_per_1k.f16*28, 0])
    {
        for(let i=info.variants.length-1; i>=0; --i)
        {
            const need=info.variants[i].min_vram_mb.f16+headroom;
            if(hfGpus.some(g=>(g.vram_total_mb||0)>=need))
                return i;
        }
    }
    return -1;
}

function hfRenderResult()
{
    const info=hfRepoInfo;
    info.preselect=hfPreselect(info);

    const summary=[info.architecture, hfFormatParams(info.parameter_count),
        info.context_length?'max context '+Math.round(info.context_length/1024)+'K':'',
        info.variants.length+' variant'+(info.variants.length===1?'':'s')].filter(Boolean).join(' · ');

    let warnings='';
    if(info.gated&&!info.token_configured)
        warnings+='<div class="hf-warning">This repo is gated: accept its terms on huggingface.co and set HF_TOKEN for the server, or downloads will be refused.</div>';
    if(!info.persisted)
        warnings+='<div class="hf-warning">The server has no injected_config_dir, so this model will be forgotten on restart.</div>';
    if(!info.kv_mb_per_1k.f16)
        warnings+='<div class="hf-warning">Could not read the model\'s attention layout, so context sizing will be rough.</div>';

    let projectorField='';
    if(info.projectors.length)
    {
        const options=info.projectors.map(p=>'<option value="'+hfEscape(p.path)+'"'+(p.path===info.default_projector?' selected':'')+'>'
            +hfEscape(p.path)+' ('+hfFormatMb(p.size_mb)+')</option>').join('');
        projectorField='<div class="hf-field"><span class="hf-label">Vision projector</span>'
            +'<select class="hf-select" id="hfProjector" onchange="hfRenderVariants()"><option value="">None (text only)</option>'+options+'</select></div>';
    }

    const defaultContext=Math.min(info.context_length||32768, 32768);

    document.getElementById('hfResult').innerHTML=
        '<div class="hf-summary"><strong>'+hfEscape(info.repo)+'</strong>'+(info.revision!=='main'?' @ '+hfEscape(info.revision):'')+' — '+hfEscape(summary)+'</div>'
        +warnings
        +'<div class="hf-fields">'
        +  '<div class="hf-field wide"><span class="hf-label">Model name</span>'
        +    '<input class="hf-input" id="hfName" value="'+hfEscape(info.suggested_name)+'" oninput="hfCheckName()"></div>'
        +  '<div class="hf-field"><span class="hf-label">KV cache</span>'
        +    '<select class="hf-select" id="hfKvType" onchange="hfRenderVariants()">'
        +      '<option value="f16">f16</option><option value="q8_0">q8_0 (about half the memory)</option><option value="q4_0">q4_0</option></select></div>'
        +  projectorField
        +  '<div class="hf-field"><span class="hf-label">Default context</span>'
        +    '<input class="hf-input short" id="hfContext" type="number" min="1024" step="1024" value="'+defaultContext+'"></div>'
        +'</div>'
        +'<div class="hf-warning" id="hfNameWarning" style="display:none;"></div>'
        +'<table><thead><tr><th></th><th>Variant</th><th>Download</th><th>Min VRAM</th><th>Fits</th></tr></thead>'
        +'<tbody id="hfVariantRows"></tbody></table>'
        +'<div class="hf-actions">'
        +  '<button class="btn btn-primary" id="hfAddDownloadBtn" onclick="hfAdd(true)">Add &amp; Download</button>'
        +  '<button class="btn" id="hfAddBtn" onclick="hfAdd(false)" title="Download later, the first time the model is loaded">Add without downloading</button>'
        +  '<span class="hf-message" id="hfAddMessage"></span>'
        +'</div>';

    document.getElementById('hfResult').style.display='';
    hfRenderVariants();
    hfCheckName();
}

function hfCheckName()
{
    const name=document.getElementById('hfName').value.trim();
    const warning=document.getElementById('hfNameWarning');
    if(name&&hfModelNames.has(name))
    {
        warning.innerHTML='A model named "'+hfEscape(name)+'" already exists. Choose another name, or '
            +'<label><input type="checkbox" id="hfReplace"> replace its config</label>.';
        warning.style.display='';
    }
    else
    {
        warning.innerHTML='';
        warning.style.display='none';
    }
}

async function hfAdd(download)
{
    const info=hfRepoInfo;
    const quantizations=[...document.querySelectorAll('.hf-variant:checked')].map(el=>el.dataset.quant);
    if(!quantizations.length)
    {
        hfSetMessage('hfAddMessage', 'Select at least one variant.', 'error');
        return;
    }

    const replaceEl=document.getElementById('hfReplace');
    const body={
        repo: info.repo+(info.revision!=='main'?'/tree/'+info.revision:''),
        model: document.getElementById('hfName').value.trim(),
        quantizations,
        projector: hfSelectedProjector(),
        kv_cache_type: hfSelectedKvType(),
        default_context: parseInt(document.getElementById('hfContext').value, 10)||0,
        replace: !!(replaceEl&&replaceEl.checked),
        download
    };

    const buttons=[document.getElementById('hfAddBtn'), document.getElementById('hfAddDownloadBtn')];
    buttons.forEach(b=>b.disabled=true);
    hfSetMessage('hfAddMessage', 'Adding...', '');

    try
    {
        const resp=await fetch('/api/huggingface/add', {
            method: 'POST',
            headers: {'Content-Type': 'application/json'},
            body: JSON.stringify(body)
        });
        const data=await resp.json();
        if(!resp.ok)
        {
            hfSetMessage('hfAddMessage', (data.error&&data.error.message)||('Add failed (HTTP '+resp.status+')'), 'error');
            return;
        }

        hfModelNames.add(data.model);
        hfCheckName();

        const verb=data.replaced?'Replaced':'Added';
        const failed=(data.downloads||[]).filter(d=>!['started', 'queued', 'already_downloaded'].includes(d.status));
        if(!download)
        {
            hfSetMessage('hfAddMessage', verb+' "'+data.model+'". It downloads the first time it is loaded from the Configuration page.', 'success');
        }
        else if(failed.length)
        {
            hfSetMessage('hfAddMessage', verb+' "'+data.model+'", but the download failed for '
                +failed.map(d=>d.variant+' ('+d.status+')').join(', ')+'.', 'error');
        }
        else
        {
            hfSetMessage('hfAddMessage', verb+' "'+data.model+'". Downloading: progress is under Active Downloads.', 'success');
        }

        refreshStorage();
        if(download&&data.downloads.some(d=>d.status==='started'))
            hfWatchDownloads(data.model);
    }
    catch(e)
    {
        hfSetMessage('hfAddMessage', 'Network error adding the model.', 'error');
    }
    finally
    {
        buttons.forEach(b=>b.disabled=false);
    }
}

/// Report the outcome once the model's downloads finish (Active Downloads shows progress meanwhile).
function hfWatchDownloads(model)
{
    if(hfPollTimer) clearInterval(hfPollTimer);
    let seen=false;
    let checks=0;

    hfPollTimer=setInterval(async ()=>{
        const data=await fetchJson('/api/downloads');
        const active=((data&&data.downloads)||[]).some(d=>d.model===model);
        if(active)
        {
            seen=true;
            return;
        }
        if(!seen&&++checks<5) return;

        clearInterval(hfPollTimer);
        hfPollTimer=null;
        const status=await fetchJson('/api/models/'+encodeURIComponent(model)+'/download');
        if(status&&status.error)
            hfSetMessage('hfAddMessage', 'Download of "'+model+'" failed: '+status.error, 'error');
        else
            hfSetMessage('hfAddMessage', 'Downloaded "'+model+'". Select it under Startup Models on the Configuration page to load it.', 'success');
        refreshStorage();
    }, 2000);
}

function versionBadgeText(data)
{
    let text="v"+data.version;
    if(data.build&&data.buildTime)
    {
        const built=new Date(data.buildTime);
        if(!isNaN(built))
            text+=" \u00b7 built "+built.toLocaleString([], {month: "short", day: "numeric", hour: "2-digit", minute: "2-digit"});
    }
    return text;
}

function setVersionBadge(data)
{
    const badge=document.getElementById("versionBadge");
    badge.textContent=versionBadgeText(data);
    badge.title=data.buildTime?"Built "+data.buildTime:"";
}

async function loadVersion()
{
    const data=await fetchJson("/api/version");
    if(data)
    {
        setVersionBadge(data);
    }
}

loadVersion();
setInterval(loadVersion, 15000);
refreshStorage();
setInterval(refreshStorage, POLL_INTERVAL);
</script>
</body>
</html>)HTML";

} // namespace server
} // namespace arbiterAI

#endif//_ARBITERAI_SERVER_DASHBOARD_H_
