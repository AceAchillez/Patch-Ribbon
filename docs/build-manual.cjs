// Builds Patch-Ribbon-User-Manual.pdf and the two diagrams in docs/images.
//
//   node docs/build-manual.cjs
//
// The version shown in the manual comes from the VERSION file at the repository
// root. Printing to PDF needs Google Chrome or Microsoft Edge.
const fs = require('fs');
const path = require('path');
const os = require('os');
const { execFileSync } = require('child_process');

const root = path.resolve(__dirname, '..');
const version = fs.readFileSync(path.join(root, 'VERSION'), 'utf8').trim();
if (!/^\d+\.\d+\.\d+$/.test(version)) throw new Error(`VERSION must hold one major.minor.patch line, found '${version}'`);
const imgDir = path.join(root, 'docs/images');
fs.mkdirSync(imgDir, { recursive: true });

function toDataUri(filePath, mime) {
  const buf = fs.readFileSync(filePath);
  return `data:${mime};base64,${buf.toString('base64')}`;
}

// 1. Standalone SVG: Windows 11 & macOS Visual Install Walkthrough
const installFlowSvg = `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1120 350" font-family="Segoe UI, -apple-system, BlinkMacSystemFont, Inter, sans-serif">
  <defs>
    <linearGradient id="cardBg" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0%" stop-color="#1E1D1B"/>
      <stop offset="100%" stop-color="#151413"/>
    </linearGradient>
    <linearGradient id="winBlue" x1="0" y1="0" x2="1" y2="1">
      <stop offset="0%" stop-color="#005FB8"/>
      <stop offset="100%" stop-color="#004488"/>
    </linearGradient>
    <linearGradient id="aquaGrad" x1="0" y1="0" x2="1" y2="0">
      <stop offset="0%" stop-color="#85CED1"/>
      <stop offset="100%" stop-color="#56B4B8"/>
    </linearGradient>
  </defs>

  <!-- LEFT PANEL: WINDOWS 11 -->
  <rect x="4" y="4" width="544" height="342" rx="14" fill="url(#cardBg)" stroke="#33312D" stroke-width="1.5"/>
  <rect x="22" y="20" width="112" height="24" rx="12" fill="#85CED1" fill-opacity="0.14" stroke="#85CED1" stroke-opacity="0.45"/>
  <text x="78" y="36" fill="#85CED1" font-size="11" font-weight="700" text-anchor="middle" letter-spacing="0.8">WINDOWS 11</text>
  <text x="146" y="36" fill="#F3F1EC" font-size="15" font-weight="700">First-Run SmartScreen Guide</text>

  <!-- Step 1 Mini -->
  <rect x="24" y="60" width="234" height="178" rx="10" fill="url(#winBlue)" stroke="#2B88D8" stroke-width="1.2"/>
  <text x="40" y="88" fill="#FFFFFF" font-size="13.5" font-weight="700">Windows protected your PC</text>
  <text x="40" y="110" fill="#D5E9FA" font-size="10.5">Microsoft Defender SmartScreen</text>
  <text x="40" y="125" fill="#D5E9FA" font-size="10.5">prevented an unrecognized app</text>
  <text x="40" y="140" fill="#D5E9FA" font-size="10.5">from starting.</text>
  <!-- Highlighted More info link -->
  <rect x="36" y="154" width="84" height="24" rx="5" fill="#171615" fill-opacity="0.45" stroke="#85CED1" stroke-width="1.8"/>
  <text x="45" y="170" fill="#85CED1" font-size="11.5" font-weight="700" text-decoration="underline">More info</text>
  <circle cx="132" cy="166" r="10" fill="#85CED1"/>
  <text x="132" y="170" fill="#141312" font-size="11" font-weight="800" text-anchor="middle">1</text>
  <!-- Don't run button -->
  <rect x="150" y="200" width="92" height="26" rx="4" fill="#FFFFFF" fill-opacity="0.22" stroke="#FFFFFF" stroke-opacity="0.5"/>
  <text x="196" y="217" fill="#FFFFFF" font-size="10.5" text-anchor="middle">Don't run</text>

  <!-- Arrow -->
  <path d="M268 148 L290 148" stroke="#85CED1" stroke-width="2.5" stroke-linecap="round"/>
  <path d="M284 142 L292 148 L284 154" fill="none" stroke="#85CED1" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"/>

  <!-- Step 2 Mini -->
  <rect x="300" y="60" width="228" height="178" rx="10" fill="url(#winBlue)" stroke="#2B88D8" stroke-width="1.2"/>
  <text x="316" y="88" fill="#FFFFFF" font-size="13.5" font-weight="700">Windows protected your PC</text>
  <text x="316" y="112" fill="#E6F2FD" font-size="10.5">App: PatchRibbon-${version}-...exe</text>
  <text x="316" y="128" fill="#E6F2FD" font-size="10.5">Publisher: Unknown publisher</text>
  <!-- Run anyway button highlighted -->
  <rect x="316" y="196" width="98" height="30" rx="5" fill="#85CED1" stroke="#FFFFFF" stroke-width="1.5"/>
  <text x="365" y="215" fill="#141312" font-size="11.5" font-weight="800" text-anchor="middle">Run anyway</text>
  <circle cx="316" cy="188" r="10" fill="#F0B44C"/>
  <text x="316" y="192" fill="#141312" font-size="11" font-weight="800" text-anchor="middle">2</text>
  <rect x="424" y="198" width="88" height="26" rx="4" fill="#FFFFFF" fill-opacity="0.18"/>
  <text x="468" y="215" fill="#DCEBFA" font-size="10.5" text-anchor="middle">Don't run</text>

  <!-- Bottom note Windows -->
  <rect x="24" y="254" width="504" height="74" rx="9" fill="#242320" stroke="#383530"/>
  <text x="40" y="276" fill="#85CED1" font-size="12" font-weight="700">Why does this appear?</text>
  <text x="40" y="295" fill="#D5D1C8" font-size="11">Patch Ribbon is 100% free software without a paid corporate EV signing certificate.</text>
  <text x="40" y="312" fill="#D5D1C8" font-size="11">Click  1  More info  →  2  Run anyway  once; future launches open immediately from Start.</text>

  <!-- RIGHT PANEL: MACOS -->
  <rect x="572" y="4" width="544" height="342" rx="14" fill="url(#cardBg)" stroke="#33312D" stroke-width="1.5"/>
  <rect x="590" y="20" width="134" height="24" rx="12" fill="#85CED1" fill-opacity="0.14" stroke="#85CED1" stroke-opacity="0.45"/>
  <text x="657" y="36" fill="#85CED1" font-size="11" font-weight="700" text-anchor="middle" letter-spacing="0.8">macOS 14.2+</text>
  <text x="736" y="36" fill="#F3F1EC" font-size="15" font-weight="700">Drag to Applications &amp; Audio Access</text>

  <!-- DMG Window Card -->
  <rect x="592" y="60" width="242" height="178" rx="10" fill="#252422" stroke="#45423C" stroke-width="1.2"/>
  <circle cx="608" cy="75" r="4.5" fill="#FF5F56"/>
  <circle cx="622" cy="75" r="4.5" fill="#FFBD2E"/>
  <circle cx="636" cy="75" r="4.5" fill="#27C93F"/>
  <text x="713" y="79" fill="#ACA79E" font-size="10.5" font-weight="600" text-anchor="middle">Patch Ribbon ${version}</text>
  <line x1="592" y1="89" x2="834" y2="89" stroke="#383530"/>

  <!-- App Icon -->
  <rect x="618" y="114" width="58" height="58" rx="13" fill="#141312" stroke="#85CED1" stroke-width="1.6"/>
  <path d="M629 138 H642 L651 129 H665 M629 148 H642 L651 157 H665" fill="none" stroke="#85CED1" stroke-width="4" stroke-linecap="round" stroke-linejoin="round"/>
  <text x="647" y="191" fill="#F3F1EC" font-size="10.5" font-weight="600" text-anchor="middle">Patch Ribbon</text>

  <!-- Drag Arrow -->
  <path d="M686 143 C704 128, 722 128, 740 143" fill="none" stroke="#85CED1" stroke-width="2.6" stroke-dasharray="4 3"/>
  <path d="M735 137 L743 144 L734 148" fill="none" stroke="#85CED1" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/>
  <circle cx="713" cy="118" r="10" fill="#85CED1"/>
  <text x="713" y="122" fill="#141312" font-size="11" font-weight="800" text-anchor="middle">1</text>

  <!-- Applications Folder -->
  <rect x="752" y="118" width="60" height="50" rx="8" fill="#3282F6" fill-opacity="0.24" stroke="#5CA3FF" stroke-width="1.5"/>
  <path d="M752 128 H776 L782 120 H758 Z" fill="#5CA3FF"/>
  <text x="782" y="191" fill="#F3F1EC" font-size="10.5" font-weight="600" text-anchor="middle">Applications</text>
  <text x="713" y="220" fill="#85CED1" font-size="10.5" font-weight="600" text-anchor="middle">Apple Notarized — No Gatekeeper Warning</text>

  <!-- Permission Dialog Card -->
  <rect x="852" y="60" width="244" height="178" rx="10" fill="#2A2927" stroke="#4A4740" stroke-width="1.2"/>
  <circle cx="974" cy="92" r="16" fill="#85CED1" fill-opacity="0.16" stroke="#85CED1"/>
  <path d="M967 92 H973 L978 86 H983 M967 96 H973 L978 101 H983" fill="none" stroke="#85CED1" stroke-width="2.2" stroke-linecap="round"/>
  <text x="974" y="124" fill="#FFFFFF" font-size="11.5" font-weight="700" text-anchor="middle">Allow "Patch Ribbon" to</text>
  <text x="974" y="140" fill="#FFFFFF" font-size="11.5" font-weight="700" text-anchor="middle">record system audio?</text>
  <text x="974" y="160" fill="#BEB9B0" font-size="10" text-anchor="middle">Required by Core Audio Process Taps</text>
  <text x="974" y="174" fill="#BEB9B0" font-size="10" text-anchor="middle">(No screen video is ever captured)</text>
  <rect x="872" y="196" width="92" height="26" rx="6" fill="#3D3B37"/>
  <text x="918" y="213" fill="#D5D1C8" font-size="10.5" text-anchor="middle">Don't Allow</text>
  <rect x="976" y="196" width="102" height="26" rx="6" fill="#85CED1"/>
  <text x="1027" y="213" fill="#141312" font-size="11" font-weight="800" text-anchor="middle">Allow</text>
  <circle cx="1078" cy="192" r="10" fill="#F0B44C"/>
  <text x="1078" y="196" fill="#141312" font-size="11" font-weight="800" text-anchor="middle">2</text>

  <!-- Bottom note macOS -->
  <rect x="592" y="254" width="504" height="74" rx="9" fill="#242320" stroke="#383530"/>
  <text x="608" y="276" fill="#85CED1" font-size="12" font-weight="700">Apple Silicon Native (M1 / M2 / M3 / M4)</text>
  <text x="608" y="295" fill="#D5D1C8" font-size="11">Drag Patch Ribbon into /Applications before opening so macOS saves permissions cleanly.</text>
  <text x="608" y="312" fill="#D5D1C8" font-size="11">Grant System Audio Recording (for app routes) or Microphone (for hardware audio inputs).</text>
</svg>`;

fs.writeFileSync(path.join(imgDir, 'install-flow.svg'), installFlowSvg, 'utf8');

// 2. Standalone SVG: How Patch Ribbon Works — Signal Flow Schematic
const signalFlowSvg = `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1120 390" font-family="Segoe UI, -apple-system, BlinkMacSystemFont, Inter, sans-serif">
  <defs>
    <linearGradient id="chassis" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0%" stop-color="#1E1D1B"/>
      <stop offset="100%" stop-color="#141312"/>
    </linearGradient>
    <linearGradient id="engineCore" x1="0" y1="0" x2="1" y2="1">
      <stop offset="0%" stop-color="#25292A"/>
      <stop offset="100%" stop-color="#181B1C"/>
    </linearGradient>
  </defs>

  <rect x="2" y="2" width="1116" height="386" rx="16" fill="url(#chassis)" stroke="#35322E" stroke-width="1.5"/>

  <!-- Column Headers -->
  <text x="175" y="34" fill="#85CED1" font-size="11.5" font-weight="800" text-anchor="middle" letter-spacing="1.2">1 · AUDIO SOURCES (INPUTS)</text>
  <text x="560" y="34" fill="#85CED1" font-size="11.5" font-weight="800" text-anchor="middle" letter-spacing="1.2">2 · PATCH RIBBON REAL-TIME C++20 CORE</text>
  <text x="945" y="34" fill="#85CED1" font-size="11.5" font-weight="800" text-anchor="middle" letter-spacing="1.2">3 · DESTINATIONS (OUTPUTS)</text>

  <!-- LEFT: 3 Source Cards -->
  <!-- Source 1: Individual Apps -->
  <rect x="26" y="54" width="298" height="92" rx="10" fill="#242320" stroke="#3D3A34" stroke-width="1.2"/>
  <rect x="40" y="68" width="32" height="32" rx="8" fill="#85CED1" fill-opacity="0.16" stroke="#85CED1"/>
  <text x="56" y="89" fill="#85CED1" font-size="15" font-weight="800" text-anchor="middle">♫</text>
  <text x="84" y="81" fill="#F4F2ED" font-size="13.5" font-weight="700">Individual Apps</text>
  <text x="84" y="98" fill="#9E998F" font-size="10.5">Spotify · Chrome · Games · Discord</text>
  <text x="40" y="122" fill="#CFCBC2" font-size="10.5">Isolated per-app capture (WASAPI Process Loopback</text>
  <text x="40" y="136" fill="#CFCBC2" font-size="10.5">&amp; Core Audio Taps). Original playback keeps working.</text>

  <!-- Source 2: System Audio -->
  <rect x="26" y="160" width="298" height="92" rx="10" fill="#242320" stroke="#3D3A34" stroke-width="1.2"/>
  <rect x="40" y="174" width="32" height="32" rx="8" fill="#85CED1" fill-opacity="0.16" stroke="#85CED1"/>
  <text x="56" y="195" fill="#85CED1" font-size="15" font-weight="800" text-anchor="middle">◎</text>
  <text x="84" y="187" fill="#F4F2ED" font-size="13.5" font-weight="700">System Audio (All Apps)</text>
  <text x="84" y="204" fill="#9E998F" font-size="10.5">Full Desktop Mix · Self-Excluded</text>
  <text x="40" y="228" fill="#CFCBC2" font-size="10.5">Captures the entire OS mix while excluding Patch</text>
  <text x="40" y="242" fill="#CFCBC2" font-size="10.5">Ribbon's own renders. Starts muted for loop safety.</text>

  <!-- Source 3: Hardware Mics & Interfaces -->
  <rect x="26" y="266" width="298" height="96" rx="10" fill="#242320" stroke="#3D3A34" stroke-width="1.2"/>
  <rect x="40" y="280" width="32" height="32" rx="8" fill="#F0B44C" fill-opacity="0.16" stroke="#F0B44C"/>
  <rect x="52" y="287" width="8" height="13" rx="4" fill="none" stroke="#F0B44C" stroke-width="2"/>
  <path d="M49 296 A7 7 0 0 0 63 296 M56 303 V307 M52 307 H60" fill="none" stroke="#F0B44C" stroke-width="1.8" stroke-linecap="round"/>
  <text x="84" y="293" fill="#F4F2ED" font-size="13.5" font-weight="700">Mics &amp; Audio Interfaces</text>
  <text x="84" y="310" fill="#9E998F" font-size="10.5">Stereo Pair · Left Mono · Right Mono</text>
  <text x="40" y="334" fill="#CFCBC2" font-size="10.5">Turns single-channel XLR mics (Ch 1 or Ch 2) into</text>
  <text x="40" y="348" fill="#CFCBC2" font-size="10.5">centered dual-mono stereo automatically.</text>

  <!-- Ribbon Cables Left -> Center -->
  <path d="M324 100 C356 100, 356 135, 388 135" fill="none" stroke="#85CED1" stroke-width="3"/>
  <path d="M324 206 L388 206" fill="none" stroke="#85CED1" stroke-width="3"/>
  <path d="M324 314 C356 314, 356 276, 388 276" fill="none" stroke="#F0B44C" stroke-width="3"/>

  <!-- CENTER: Engine Box -->
  <rect x="388" y="54" width="344" height="308" rx="13" fill="url(#engineCore)" stroke="#85CED1" stroke-opacity="0.65" stroke-width="1.6"/>
  <text x="560" y="82" fill="#FFFFFF" font-size="14.5" font-weight="800" text-anchor="middle">Lock-Free Multi-Route Patch Matrix</text>
  <text x="560" y="99" fill="#85CED1" font-size="10.5" font-weight="600" text-anchor="middle">Zero Audio-Callback Allocations · 32-bit Float DSP</text>

  <!-- 4 Internal DSP Modules -->
  <rect x="404" y="114" width="312" height="48" rx="8" fill="#141617" stroke="#334446"/>
  <text x="418" y="134" fill="#85CED1" font-size="11.3" font-weight="700">Adaptive Cross-Clock Drift Resampler</text>
  <text x="418" y="150" fill="#C4C9CA" font-size="9.6">16-tap polyphase sinc bridges 44.1 &amp; 48 kHz clocks cleanly</text>

  <rect x="404" y="172" width="312" height="48" rx="8" fill="#141617" stroke="#334446"/>
  <text x="418" y="192" fill="#85CED1" font-size="11.3" font-weight="700">Per-Route Fader, Swap L↔R, Mono &amp; Solo</text>
  <text x="418" y="208" fill="#C4C9CA" font-size="9.6">−60 to +12 dB audio taper · 15 ms click-free gain ramps</text>

  <rect x="404" y="230" width="312" height="48" rx="8" fill="#141617" stroke="#334446"/>
  <text x="418" y="250" fill="#85CED1" font-size="11.3" font-weight="700">1-to-Many Splits &amp; Soft-Limited Bus Summing</text>
  <text x="418" y="266" fill="#C4C9CA" font-size="9.6">Sum multiple apps + mics into one bus without digital clip</text>

  <rect x="404" y="288" width="312" height="54" rx="8" fill="#231E15" stroke="#6E5326"/>
  <text x="418" y="308" fill="#F0B44C" font-size="11.3" font-weight="700">Feedback Guard · Hot-Plug Recovery · Safe Mute</text>
  <text x="418" y="325" fill="#DFD5C5" font-size="9.6">Blocks loops &amp; auto-reconnects relaunched apps or DACs</text>

  <!-- Ribbon Cables Center -> Right -->
  <path d="M732 135 C764 135, 764 104, 796 104" fill="none" stroke="#85CED1" stroke-width="3"/>
  <path d="M732 206 L796 206" fill="none" stroke="#85CED1" stroke-width="3"/>
  <path d="M732 276 C764 276, 764 312, 796 312" fill="none" stroke="#85CED1" stroke-width="3"/>

  <!-- RIGHT: 3 Destination Cards -->
  <!-- Dest 1: Headphones / Speakers -->
  <rect x="796" y="54" width="298" height="96" rx="10" fill="#242320" stroke="#3D3A34" stroke-width="1.2"/>
  <text x="814" y="79" fill="#F4F2ED" font-size="13.5" font-weight="700">Speakers, DACs &amp; Headphones</text>
  <text x="814" y="97" fill="#85CED1" font-size="10.5" font-weight="600">Direct Hardware Playback — Zero Extra Drivers</text>
  <text x="814" y="118" fill="#CFCBC2" font-size="10.5">Send selected apps or mics straight to USB DACs,</text>
  <text x="814" y="133" fill="#CFCBC2" font-size="10.5">HDMI monitors, Bluetooth, or studio speakers.</text>

  <!-- Dest 2: Multichannel Interfaces -->
  <rect x="796" y="162" width="298" height="88" rx="10" fill="#242320" stroke="#3D3A34" stroke-width="1.2"/>
  <text x="814" y="187" fill="#F4F2ED" font-size="13.5" font-weight="700">Multichannel Studio Pairs</text>
  <text x="814" y="204" fill="#85CED1" font-size="10.5" font-weight="600">Out Ch 1–2 · Out Ch 3–4 · Out Ch 5–6 …</text>
  <text x="814" y="224" fill="#CFCBC2" font-size="10.5">Target specific stereo pairs or mono hardware</text>
  <text x="814" y="238" fill="#CFCBC2" font-size="10.5">outputs on multi-bus interfaces in Simple or Matrix.</text>

  <!-- Dest 3: App-to-App via Virtual Cable -->
  <rect x="796" y="262" width="298" height="100" rx="10" fill="#1D2627" stroke="#85CED1" stroke-opacity="0.6" stroke-width="1.3"/>
  <text x="814" y="286" fill="#FFFFFF" font-size="13.5" font-weight="700">OBS, Discord, Zoom &amp; DAWs</text>
  <text x="814" y="303" fill="#85CED1" font-size="10.5" font-weight="700">Via Virtual Cable (VB-CABLE / BlackHole)</text>
  <text x="814" y="323" fill="#D7E4E5" font-size="10.4">Patch into CABLE Input (Win) or BlackHole (Mac),</text>
  <text x="814" y="338" fill="#D7E4E5" font-size="10.4">then pick CABLE Output / BlackHole as the Mic</text>
  <text x="814" y="352" fill="#D7E4E5" font-size="10.4">inside OBS, Discord, Zoom, or your DAW.</text>
</svg>`;

fs.writeFileSync(path.join(imgDir, 'how-it-works-flow.svg'), signalFlowSvg, 'utf8');

// Load embedded images as Data URIs for self-contained HTML -> PDF print
const heroUri = toDataUri(path.join(root, 'assets/patch-ribbon-hero.jpg'), 'image/jpeg');
const iconUri = toDataUri(path.join(root, 'assets/patch-ribbon-icon-512.png'), 'image/png');
const simpleActiveUri = toDataUri(path.join(imgDir, 'patch-ribbon-simple-active.png'), 'image/png');
const matrixActiveUri = toDataUri(path.join(imgDir, 'patch-ribbon-matrix-active.png'), 'image/png');
const macLiveUri = toDataUri(path.join(root, 'reports/patch-ribbon-macos-live.jpg'), 'image/jpeg');
const installSvgUri = 'data:image/svg+xml;base64,' + Buffer.from(installFlowSvg, 'utf8').toString('base64');
const signalSvgUri = 'data:image/svg+xml;base64,' + Buffer.from(signalFlowSvg, 'utf8').toString('base64');

const html = `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8" />
<title>Patch Ribbon — User Manual &amp; Installation Guide (v${version})</title>
<style>
  @page {
    size: letter portrait;
    margin: 0;
  }
  * {
    box-sizing: border-box;
    margin: 0;
    padding: 0;
    -webkit-print-color-adjust: exact !important;
    print-color-adjust: exact !important;
  }
  body {
    background: #E5E2DC;
    color: #1B1A18;
    font-family: "Segoe UI", -apple-system, BlinkMacSystemFont, "Inter", Roboto, sans-serif;
    font-size: 9.6pt;
    line-height: 1.42;
  }
  .page {
    width: 8.5in;
    height: 11in;
    background: #F8F7F3;
    position: relative;
    overflow: hidden;
    padding: 0.42in 0.48in 0.52in 0.48in;
    display: flex;
    flex-direction: column;
    justify-content: space-between;
    page-break-after: always;
    break-after: page;
  }
  .page:last-child {
    page-break-after: auto;
    break-after: auto;
  }
  .page-body {
    display: flex;
    flex-direction: column;
    gap: 12px;
  }

  /* Top Running Header for Pages 2-5 */
  .running-head {
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding-bottom: 8px;
    border-bottom: 1.5px solid #DFDDD6;
    margin-bottom: 2px;
  }
  .running-brand {
    display: flex;
    align-items: center;
    gap: 8px;
    font-weight: 800;
    font-size: 10pt;
    letter-spacing: 0.2px;
    color: #171615;
  }
  .running-brand img {
    width: 20px;
    height: 20px;
    border-radius: 5px;
  }
  .running-section {
    font-size: 8.5pt;
    font-weight: 700;
    text-transform: uppercase;
    letter-spacing: 1.1px;
    color: #13767B;
  }

  /* Page Footer */
  .page-footer {
    display: flex;
    align-items: center;
    justify-content: space-between;
    padding-top: 7px;
    border-top: 1px solid #DFDDD6;
    font-size: 8pt;
    color: #6B675E;
  }
  .page-num {
    font-weight: 800;
    color: #171615;
    font-variant-numeric: tabular-nums;
  }

  /* Cover Hero */
  .cover-hero {
    background: #141312;
    border-radius: 14px;
    overflow: hidden;
    color: #F4F2ED;
    border: 1.5px solid #2C2A26;
    box-shadow: 0 8px 22px rgba(20, 19, 18, 0.14);
  }
  .cover-hero-img-wrap {
    position: relative;
    height: 196px;
    overflow: hidden;
    background: #0F0E0D;
  }
  .cover-hero-img-wrap img.hero-bg {
    width: 82%;
    height: 100%;
    margin-left: 18%;
    object-fit: cover;
    object-position: right 48%;
    display: block;
  }
  .cover-overlay {
    position: absolute;
    inset: 0;
    background: linear-gradient(90deg, #100F0E 0%, #100F0E 36%, rgba(16,15,14,0.82) 50%, rgba(16,15,14,0.0) 68%);
    padding: 20px 24px;
    display: flex;
    flex-direction: column;
    justify-content: center;
  }
  .cover-badge {
    display: inline-block;
    width: fit-content;
    padding: 3px 10px;
    border-radius: 999px;
    background: rgba(133, 206, 209, 0.16);
    border: 1px solid rgba(133, 206, 209, 0.5);
    color: #85CED1;
    font-size: 7.8pt;
    font-weight: 800;
    letter-spacing: 1.1px;
    text-transform: uppercase;
    margin-bottom: 9px;
  }
  .cover-title-row {
    display: flex;
    align-items: center;
    gap: 12px;
    margin-bottom: 6px;
  }
  .cover-title-row img {
    width: 40px;
    height: 40px;
    border-radius: 10px;
  }
  .cover-title {
    font-size: 24pt;
    font-weight: 800;
    letter-spacing: -0.5px;
    line-height: 1.05;
    color: #FFFFFF;
  }
  .cover-sub {
    font-size: 9.7pt;
    color: #D7D3CA;
    max-width: 280px;
    line-height: 1.38;
  }
  .cover-strip {
    display: grid;
    grid-template-columns: repeat(3, 1fr);
    background: #1E1D1B;
    border-top: 1px solid #2F2D28;
    padding: 10px 18px;
    gap: 14px;
  }
  .cover-strip-item strong {
    display: block;
    color: #85CED1;
    font-size: 8.3pt;
    text-transform: uppercase;
    letter-spacing: 0.6px;
    margin-bottom: 2px;
  }
  .cover-strip-item span {
    font-size: 8.5pt;
    color: #DDD9D0;
  }

  /* Headings & Typography */
  h2 {
    font-size: 13.5pt;
    font-weight: 800;
    color: #171615;
    letter-spacing: -0.2px;
    margin-bottom: 3px;
  }
  h3 {
    font-size: 10.4pt;
    font-weight: 800;
    color: #171615;
    margin-bottom: 4px;
  }
  .lead {
    font-size: 9.5pt;
    color: #45423B;
  }
  code {
    font-family: Consolas, "SF Mono", Menlo, monospace;
    font-size: 8.4pt;
    background: #ECEAE3;
    border: 1px solid #DCD9CE;
    padding: 1px 5px;
    border-radius: 4px;
    color: #151413;
  }

  /* Download Cards Grid */
  .dl-grid {
    display: grid;
    grid-template-columns: repeat(3, 1fr);
    gap: 10px;
  }
  .dl-card {
    background: #FFFFFF;
    border: 1.5px solid #DEDBD2;
    border-radius: 11px;
    padding: 11px 12px;
    display: flex;
    flex-direction: column;
    gap: 5px;
  }
  .dl-card.recommended {
    border-color: #188388;
    box-shadow: 0 3px 10px rgba(24, 131, 136, 0.09);
  }
  .dl-pill {
    display: inline-block;
    width: fit-content;
    font-size: 7.2pt;
    font-weight: 800;
    text-transform: uppercase;
    letter-spacing: 0.7px;
    padding: 2px 7px;
    border-radius: 999px;
    background: #E2F4F5;
    color: #0E696E;
  }
  .dl-pill.neutral {
    background: #EFECE6;
    color: #57534A;
  }
  .dl-file {
    font-family: Consolas, "SF Mono", monospace;
    font-size: 6.7pt;
    font-weight: 700;
    color: #0E696E;
    background: #F2F8F8;
    border: 1px solid #CBE6E8;
    padding: 4px 5px;
    border-radius: 5px;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .dl-desc {
    font-size: 8.5pt;
    color: #47443D;
    line-height: 1.36;
  }

  /* Callout Boxes */
  .callout {
    border-radius: 10px;
    padding: 9px 13px;
    display: flex;
    gap: 10px;
    align-items: flex-start;
    font-size: 8.8pt;
    line-height: 1.38;
  }
  .callout-aqua {
    background: #EAF6F6;
    border: 1.2px solid #9FD5D8;
    color: #16383A;
  }
  .callout-amber {
    background: #FDF5E6;
    border: 1.2px solid #E8C27A;
    color: #3D2B0B;
  }
  .callout-dark {
    background: #1B1A18;
    border: 1.2px solid #34322E;
    color: #EAE6DF;
  }
  .callout-icon {
    font-size: 13pt;
    line-height: 1;
    flex-shrink: 0;
    margin-top: 1px;
  }

  /* Two-Column Cards */
  .two-col {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 12px;
  }
  .card {
    background: #FFFFFF;
    border: 1.2px solid #DFDDD5;
    border-radius: 11px;
    padding: 11px 13px;
  }
  .step-list {
    list-style: none;
    display: flex;
    flex-direction: column;
    gap: 6px;
    margin-top: 5px;
  }
  .step-list li {
    display: flex;
    gap: 8px;
    align-items: flex-start;
    font-size: 8.7pt;
    color: #2D2B27;
  }
  .step-num {
    width: 18px;
    height: 18px;
    border-radius: 50%;
    background: #171615;
    color: #85CED1;
    font-weight: 800;
    font-size: 8pt;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    flex-shrink: 0;
    margin-top: 1px;
  }

  /* Screenshots & Diagrams */
  .diagram-frame {
    width: 100%;
    border-radius: 12px;
    overflow: hidden;
    display: block;
    box-shadow: 0 4px 14px rgba(0, 0, 0, 0.10);
  }
  .screenshot-card {
    background: #171615;
    border-radius: 11px;
    padding: 6px;
    border: 1.2px solid #2E2C28;
    box-shadow: 0 5px 15px rgba(0, 0, 0, 0.13);
  }
  .screenshot-card img {
    width: 100%;
    display: block;
    border-radius: 7px;
  }
  .screenshot-caption {
    font-size: 8pt;
    color: #BCB8AE;
    padding: 5px 6px 2px 6px;
    display: flex;
    justify-content: space-between;
  }

  /* Annotated Legend Grid (Page 4) */
  .legend-grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 6px 12px;
    background: #FFFFFF;
    border: 1.2px solid #DFDDD5;
    border-radius: 10px;
    padding: 9px 12px;
  }
  .legend-item {
    display: flex;
    gap: 7px;
    align-items: flex-start;
    font-size: 8.3pt;
    line-height: 1.32;
    color: #33312C;
  }
  .pin {
    width: 17px;
    height: 17px;
    border-radius: 50%;
    background: #147A7F;
    color: #FFFFFF;
    font-size: 7.8pt;
    font-weight: 800;
    display: inline-flex;
    align-items: center;
    justify-content: center;
    flex-shrink: 0;
    margin-top: 1px;
  }

  /* Recipes & Tables (Page 5) */
  .recipe-grid {
    display: grid;
    grid-template-columns: repeat(3, 1fr);
    gap: 9px;
  }
  .recipe-box {
    background: #FFFFFF;
    border: 1.2px solid #DFDDD5;
    border-radius: 10px;
    padding: 9px 11px;
    display: flex;
    flex-direction: column;
    gap: 4px;
  }
  .recipe-flow {
    background: #171615;
    color: #85CED1;
    font-family: Consolas, "SF Mono", monospace;
    font-size: 7.4pt;
    font-weight: 700;
    padding: 4px 7px;
    border-radius: 5px;
    margin: 2px 0;
  }
  table.clean-table {
    width: 100%;
    border-collapse: collapse;
    background: #FFFFFF;
    border-radius: 9px;
    overflow: hidden;
    border: 1.2px solid #DFDDD5;
    font-size: 8.2pt;
  }
  table.clean-table th {
    background: #1E1D1B;
    color: #85CED1;
    text-align: left;
    padding: 5px 9px;
    font-size: 7.6pt;
    text-transform: uppercase;
    letter-spacing: 0.6px;
  }
  table.clean-table td {
    padding: 4.5px 9px;
    border-top: 1px solid #ECEAE2;
    color: #2C2A26;
  }
</style>
</head>
<body>

<!-- ==================== PAGE 1: COVER & CHOOSING YOUR DOWNLOAD ==================== -->
<section class="page">
  <div class="page-body">
    <div class="cover-hero">
      <div class="cover-hero-img-wrap">
        <img class="hero-bg" src="${heroUri}" alt="Patch Ribbon Hardware VFD Faceplate" />
        <div class="cover-overlay">
          <span class="cover-badge">User Manual &amp; Setup Guide · v${version}</span>
          <div class="cover-title-row">
            <img src="${iconUri}" alt="Patch Ribbon Icon" />
            <div class="cover-title">Patch Ribbon</div>
          </div>
          <p class="cover-sub">
            Native desktop audio patchbay for <strong>Windows 11</strong> and <strong>macOS</strong>.
            Route apps, microphones, and system audio anywhere with hardware-style VFD metering.
          </p>
        </div>
      </div>
      <div class="cover-strip">
        <div class="cover-strip-item">
          <strong>Per-App &amp; Mic Routing</strong>
          <span>Split or mix Spotify, browsers, games, system audio &amp; studio mics live.</span>
        </div>
        <div class="cover-strip-item">
          <strong>Built for Live Reliability</strong>
          <span>Safe-Muted boot, feedback loop guard, 6 scene slots &amp; hot-plug recovery.</span>
        </div>
        <div class="cover-strip-item">
          <strong>100% Free &amp; Local</strong>
          <span>No account, no cloud, no telemetry, and zero audio-callback bloat.</span>
        </div>
      </div>
    </div>

    <div>
      <h2>1. Which File Should You Download?</h2>
      <p class="lead">
        On the GitHub <strong>Releases</strong> page, ignore the <code>Source code</code> archives at the bottom and download the single file that matches your computer:
      </p>
    </div>

    <div class="dl-grid">
      <div class="dl-card recommended">
        <span class="dl-pill">Recommended · Windows 11</span>
        <h3>Windows 11 Installer</h3>
        <div class="dl-file">PatchRibbon-${version}-Windows-11-Installer.exe</div>
        <p class="dl-desc">
          One-click setup for any 64-bit Windows 11 PC. Installs per-user (no admin password needed), creates <strong>Start Menu</strong> and <strong>Desktop</strong> shortcuts, includes this PDF manual, and uninstalls cleanly from Windows Settings.
        </p>
      </div>

      <div class="dl-card recommended">
        <span class="dl-pill">Recommended · macOS</span>
        <h3>macOS Disk Image</h3>
        <div class="dl-file">PatchRibbon-${version}-macOS-Apple-Silicon.dmg</div>
        <p class="dl-desc">
          For Apple Silicon Macs (<strong>M1, M2, M3, M4</strong>) running <strong>macOS 14.2 Sonoma or newer</strong>. Signed and <strong>Apple Notarized</strong> — just open the DMG and drag <strong>Patch Ribbon</strong> into <strong>Applications</strong>.
        </p>
      </div>

      <div class="dl-card">
        <span class="dl-pill neutral">Optional · No Install</span>
        <h3>Windows 11 Portable ZIP</h3>
        <div class="dl-file">PatchRibbon-${version}-Windows-11-Portable.zip</div>
        <p class="dl-desc">
          Prefer not to run an installer? Extract the entire folder anywhere (Desktop, USB drive, or tools folder) and double-click <strong>PatchRibbon.exe</strong>. Keep all extracted files and folders together.
        </p>
      </div>
    </div>

    <div class="callout callout-amber">
      <span class="callout-icon">💡</span>
      <div>
        <strong>Common GitHub Pitfall — Don't Click the Green "Code → Download ZIP" Button!</strong><br />
        On GitHub's main repository page, the green <strong>&lt;&gt; Code → Download ZIP</strong> button only downloads uncompiled C++ source files for developers (there is no <code>.exe</code> or <code>.app</code> inside it). Always download from the <strong>Direct Download Links</strong> at the top of the README or under <strong>Releases</strong> on the right sidebar.
      </div>
    </div>

    <div class="two-col">
      <div class="card">
        <h3>System Requirements</h3>
        <ul class="step-list">
          <li><span class="step-num">W</span><span><strong>Windows 11 (64-bit, build 22000+):</strong> Uses Windows Process Loopback and native Qt Widgets. All required runtime libraries are included.</span></li>
          <li><span class="step-num">M</span><span><strong>macOS 14.2+ (Apple Silicon arm64):</strong> Uses Apple's native Core Audio Process Taps API introduced in macOS 14.2 Sonoma.</span></li>
        </ul>
      </div>
      <div class="card">
        <h3>Do I Need a Virtual Audio Cable?</h3>
        <ul class="step-list">
          <li><span class="step-num">✓</span><span><strong>Routing to Headphones, Speakers, DACs, or Interfaces:</strong> Works immediately out of the box — nothing else to install.</span></li>
          <li><span class="step-num">+</span><span><strong>Sending audio INTO Discord, OBS, or Zoom:</strong> Install a free virtual cable like <strong>VB-CABLE</strong> (Windows) or <strong>BlackHole 2ch</strong> (macOS) so receiving apps see a virtual mic input.</span></li>
        </ul>
      </div>
    </div>
  </div>

  <footer class="page-footer">
    <span>Patch Ribbon User Manual · v${version} (Windows 11 &amp; macOS)</span>
    <span>github.com/AceAchillez/Patch-Ribbon</span>
    <span class="page-num">Page 01 / 05</span>
  </footer>
</section>

<!-- ==================== PAGE 2: STEP-BY-STEP INSTALLATION ==================== -->
<section class="page">
  <div class="page-body">
    <header class="running-head">
      <div class="running-brand"><img src="${iconUri}" alt="" /> Patch Ribbon</div>
      <div class="running-section">Section 2 · Installation &amp; First-Launch Setup</div>
    </header>

    <div>
      <h2>2. Step-by-Step Installation &amp; First Launch</h2>
      <p class="lead">
        Installation takes under 30 seconds on both platforms. Follow the visual guide below for first-launch security prompts.
      </p>
    </div>

    <img class="diagram-frame" src="${installSvgUri}" alt="Windows 11 SmartScreen and macOS DMG Install Guide" />

    <div class="two-col">
      <div class="card">
        <h3>Installing on Windows 11</h3>
        <ol class="step-list">
          <li><span class="step-num">1</span><span>Download and open <code>PatchRibbon-${version}-Windows-11-Installer.exe</code>.</span></li>
          <li><span class="step-num">2</span><span>Windows may warn about the unsigned installer. Confirm its SHA-256 hash matches the release before opening it.</span></li>
          <li><span class="step-num">3</span><span>Keep <strong>Create a desktop shortcut</strong> checked if you want a Desktop icon, click <strong>Install</strong>, and launch <strong>Patch Ribbon</strong>.</span></li>
          <li><span class="step-num">4</span><span><em>Portable ZIP users:</em> Right-click the <code>.zip</code> → <strong>Extract All…</strong> first (do not run from inside Explorer's unextracted ZIP preview), then open <code>PatchRibbon.exe</code>.</span></li>
        </ol>
      </div>

      <div class="card">
        <h3>Installing on macOS (Apple Silicon)</h3>
        <ol class="step-list">
          <li><span class="step-num">1</span><span>Download and double-click <code>PatchRibbon-${version}-macOS-Apple-Silicon.dmg</code>.</span></li>
          <li><span class="step-num">2</span><span>Drag <strong>Patch Ribbon.app</strong> onto the <strong>Applications</strong> folder shortcut inside the DMG window, then eject the disk image.</span></li>
          <li><span class="step-num">3</span><span>Open <strong>Patch Ribbon</strong> from <strong>Applications</strong> or Spotlight. Because the app is Apple Notarized, Gatekeeper opens it cleanly.</span></li>
          <li><span class="step-num">4</span><span>When you create your first app route, click <strong>Allow</strong> on macOS's <em>System Audio Recording</em> prompt. macOS asks for <em>Microphone</em> access for hardware inputs and for any device that has inputs, such as a virtual cable, even for playback.</span></li>
        </ol>
      </div>
    </div>

    <div class="callout callout-dark">
      <span class="callout-icon">🛡️</span>
      <div>
        <strong style="color:#F0B44C;">Important First-Launch Feature: Why "SAFE MUTED" Lights Up Amber</strong><br />
        Whenever Patch Ribbon restores saved routes on startup — or whenever you patch a <strong>Microphone</strong> or <strong>System Audio</strong> — it engages <strong>Safe Mute</strong> automatically so speakers never blast unexpectedly or squeal with feedback.<br />
        <span style="color:#85CED1;"><strong>How to unmute:</strong></span> Check your meters, then click the amber <strong>SAFE MUTED</strong> button in the top-right corner (or click <strong>Unmute Now</strong> on an individual route banner). You can toggle Global Safe Mute anytime from anywhere in the OS with <strong>Ctrl+Alt+Shift+M</strong> (Windows) or <strong>Control+Option+Shift+M</strong> (macOS).
      </div>
    </div>

    <div class="callout callout-aqua">
      <span class="callout-icon">🔄</span>
      <div>
        <strong>Closing the Window Keeps Your Audio Running!</strong><br />
        Clicking the window's close button (<code>×</code> / red traffic light) hides Patch Ribbon to the <strong>Windows System Tray</strong> or <strong>macOS Menu Bar</strong> so your mic and stream routes never drop mid-call. To completely exit and stop audio routing, open <strong>Settings (⚙) → Quit Patch Ribbon</strong> or right-click the tray / menu-bar icon and choose <strong>Quit Patch Ribbon</strong>.
      </div>
    </div>
  </div>

  <footer class="page-footer">
    <span>Patch Ribbon User Manual · v${version}</span>
    <span>Installation &amp; Safe-Mute Protection</span>
    <span class="page-num">Page 02 / 05</span>
  </footer>
</section>

<!-- ==================== PAGE 3: HOW PATCH RIBBON WORKS ==================== -->
<section class="page">
  <div class="page-body">
    <header class="running-head">
      <div class="running-brand"><img src="${iconUri}" alt="" /> Patch Ribbon</div>
      <div class="running-section">Section 3 · How Patch Ribbon Works</div>
    </header>

    <div>
      <h2>3. How Patch Ribbon Works Under the Hood</h2>
      <p class="lead">
        Traditional audio routers force you to change your entire OS default playback device and install fragile kernel drivers just to split one app. Patch Ribbon taps individual apps and inputs directly in userspace and mixes them in a lock-free C++20 engine.
      </p>
    </div>

    <img class="diagram-frame" src="${signalSvgUri}" alt="Patch Ribbon Signal Flow Architecture" />

    <div class="two-col" style="align-items: start;">
      <div class="screenshot-card">
        <img src="${macLiveUri}" alt="Patch Ribbon running natively on macOS with Core Audio devices" />
        <div class="screenshot-caption">
          <span>macOS Native Workspace · 1-Click Patch Recipes</span>
          <span>Core Audio 48.0 kHz</span>
        </div>
        <div style="margin-top:6px; padding:7px 9px; border-radius:6px; background:#23221F; color:#D6D2C9; font-size:8pt; line-height:1.35;">
          <strong style="color:#85CED1;">Empty-State Recipes:</strong> On a fresh install, click <em>Route Active App</em>, <em>Monitor Mic Safely</em>, or <em>Capture System Audio</em> to create a pre-configured route in one click.
        </div>
      </div>

      <div class="card" style="display:flex; flex-direction:column; justify-content:space-between;">
        <div>
          <h3>Key Concepts Made Simple</h3>
          <ul class="step-list">
            <li>
              <span class="step-num">1</span>
              <span><strong>Non-Destructive App Capture:</strong> Tapping an app (like Spotify or Chrome) copies its live audio stream without interrupting it or forcing the app to restart. Even multi-process apps (Chrome tabs, Discord voice + notifications) are grouped automatically.</span>
            </li>
            <li>
              <span class="step-num">2</span>
              <span><strong>Automatic Clock-Drift Correction:</strong> USB mics, motherboard outputs, HDMI displays, and Bluetooth headsets all run on slightly different crystal clocks. Patch Ribbon's polyphase sinc resampler continuously trims clock drift (shown in <code>ppm</code> in the bottom Signal Trace bar) so long sessions stay glitch-free.</span>
            </li>
            <li>
              <span class="step-num">3</span>
              <span><strong>Self-Healing Routes:</strong> If you quit a game or unplug a USB headset, your route stays saved as <code>WAITING FOR APP</code> or <code>OUTPUT OFFLINE</code> and reconnects automatically the moment it returns.</span>
            </li>
          </ul>
        </div>
      </div>
    </div>
  </div>

  <footer class="page-footer">
    <span>Patch Ribbon User Manual · v${version}</span>
    <span>Audio Graph Architecture &amp; Signal Flow</span>
    <span class="page-num">Page 03 / 05</span>
  </footer>
</section>

<!-- ==================== PAGE 4: INTERFACE TOUR (SIMPLE & MATRIX) ==================== -->
<section class="page">
  <div class="page-body" style="gap: 8px;">
    <header class="running-head">
      <div class="running-brand"><img src="${iconUri}" alt="" /> Patch Ribbon</div>
      <div class="running-section">Section 4 · Interface Tour — Simple View &amp; Channel Matrix</div>
    </header>

    <div>
      <h2 style="font-size:12.6pt; margin-bottom:1px;">4. Navigating the Patchbay Interface</h2>
      <p class="lead" style="font-size:9pt;">
        Switch anytime between <strong>Simple View</strong> (horizontal console strips) and <strong>Matrix View</strong> (<code>Ctrl+M</code>, crosspoint grid).
      </p>
    </div>

    <div class="screenshot-card" style="padding: 5px;">
      <img src="${simpleActiveUri}" style="max-height: 288px; object-fit: contain; background: #141312;" alt="Patch Ribbon Simple View with active routes and VFD meters" />
      <div class="screenshot-caption" style="padding-top:3px;">
        <span><strong>Simple View:</strong> Output Bus Master VFD meters at top + per-route Input/Send VFD meters &amp; audio-taper faders</span>
        <span>3/3 Routes Live · Scene 1: Stream</span>
      </div>
    </div>

    <div class="legend-grid" style="padding: 7px 10px; gap: 5px 10px;">
      <div class="legend-item" style="font-size:7.95pt;"><span class="pin">1</span><div><strong>Sources Rail (Left):</strong> Shows <em>System Audio</em>, <em>Playing Apps</em> (with activity bars), <em>Idle Apps</em>, and <em>Mics &amp; Inputs</em>. Click <code>+</code> or drag into workspace.</div></div>
      <div class="legend-item" style="font-size:7.95pt;"><span class="pin">2</span><div><strong>Scenes 1–6 (Top Bar):</strong> Click an empty slot (or Save icon) to store your patchbay layout. Click a named slot (<code>Alt+1..6</code>) to recall instantly.</div></div>
      <div class="legend-item" style="font-size:7.95pt;"><span class="pin">3</span><div><strong>Bus Master Meters:</strong> VFD meters show total summed output headroom in dBFS whenever routes feed a destination.</div></div>
      <div class="legend-item" style="font-size:7.95pt;"><span class="pin">4</span><div><strong>Dual Route VFD Meters:</strong> Left shows <em>Input (Pre-Fader)</em> (active even while muted); right shows <em>Send (Post-Fader)</em> level to destination.</div></div>
      <div class="legend-item" style="font-size:7.95pt;"><span class="pin">5</span><div><strong>Gain Fader &amp; Strip Keys:</strong> <code>−60</code> to <code>+12 dB</code> (double-click = <code>0.0 dB</code>; wheel = <code>±0.5 dB</code>). Toggle <code>M</code> Mute, <code>S</code> per-bus Solo, <code>L↔R</code>, or <code>MONO</code>.</div></div>
      <div class="legend-item" style="font-size:7.95pt;"><span class="pin">6</span><div><strong>Signal Trace Bar (Bottom):</strong> Click any route to inspect <code>Source (#PID) → Sample Rate · Queue · Drift (ppm) → Output</code> + XRun counts.</div></div>
    </div>

    <div style="display:grid; grid-template-columns: 1.25fr 1fr; gap: 10px; align-items: stretch;">
      <div class="screenshot-card" style="padding: 5px; display:flex; align-items:center;">
        <img src="${matrixActiveUri}" style="max-height: 204px; object-fit: contain; background: #141312;" alt="Patch Ribbon Channel Matrix View with Crosspoint Inspector" />
      </div>
      <div class="card" style="padding: 8px 11px; display:flex; flex-direction:column; justify-content:center; gap:4px;">
        <h3 style="font-size:9.8pt; margin-bottom:1px;">Channel Matrix View (<code>Ctrl+M</code>)</h3>
        <ul class="step-list" style="gap:4px; margin-top:2px;">
          <li style="font-size:8.1pt;"><span class="step-num">●</span><span><strong>Click an empty jack</strong> at any Source × Output cell to patch immediately.</span></li>
          <li style="font-size:8.1pt;"><span class="step-num">◈</span><span><strong>Click a glowing Aqua jack</strong> to adjust its fader, mute/solo, and L↔R/Mono in the <strong>Crosspoint Inspector</strong> (click again to unpatch).</span></li>
          <li style="font-size:8.1pt;"><span class="step-num">⊞</span><span>Click <strong>Expand Multichannel</strong> to split 4–24 ch interfaces into stereo pairs (<code>Ch 1–2</code>, <code>Ch 3–4</code>, …).</span></li>
        </ul>
      </div>
    </div>
  </div>

  <footer class="page-footer">
    <span>Patch Ribbon User Manual · v${version}</span>
    <span>Simple View, VFD Metering &amp; Channel Matrix</span>
    <span class="page-num">Page 04 / 05</span>
  </footer>
</section>

<!-- ==================== PAGE 5: RECIPES, SHORTCUTS & TROUBLESHOOTING ==================== -->
<section class="page">
  <div class="page-body">
    <header class="running-head">
      <div class="running-brand"><img src="${iconUri}" alt="" /> Patch Ribbon</div>
      <div class="running-section">Section 5 · Studio Recipes, Shortcuts &amp; Troubleshooting</div>
    </header>

    <div>
      <h2>5. Everyday Routing Recipes, Shortcuts &amp; Fixes</h2>
      <p class="lead">
        Three real-world setups you can build in seconds, followed by keyboard shortcuts and quick troubleshooting fixes.
      </p>
    </div>

    <div class="recipe-grid">
      <div class="recipe-box">
        <h3>1. Music / App → OBS or Discord</h3>
        <div class="recipe-flow">Spotify → CABLE Input / BlackHole</div>
        <p style="font-size:8.3pt; color:#3E3B35;">
          <strong>1.</strong> Install free <em>VB-CABLE</em> (Win) or <em>BlackHole 2ch</em> (Mac).<br />
          <strong>2.</strong> In Patch Ribbon, pick <strong>Spotify</strong> (or Chrome) and set its destination to <code>CABLE Input</code> / <code>BlackHole 2ch</code>.<br />
          <strong>3.</strong> In OBS or Discord, add an Audio Input set to <code>CABLE Output</code> / <code>BlackHole 2ch</code>. Only that app is sent!
        </p>
      </div>

      <div class="recipe-box">
        <h3>2. Fix "One-Ear" XLR Studio Mic</h3>
        <div class="recipe-flow">Interface Ch 2 (Mono R) → Dual Stereo</div>
        <p style="font-size:8.3pt; color:#3E3B35;">
          <strong>1.</strong> Click <code>+</code> next to your USB audio interface under <em>Mics &amp; Hardware Inputs</em>.<br />
          <strong>2.</strong> On the route strip, change <code>Stereo pair</code> to <strong>Left channel mono</strong> (Input 1) or <strong>Right channel mono</strong> (Input 2).<br />
          <strong>3.</strong> Unmute the route — your voice now plays centered in both Left and Right ears!
        </p>
      </div>

      <div class="recipe-box">
        <h3>3. Stop "Double Monitoring"</h3>
        <div class="recipe-flow">Isolate Original App Playback</div>
        <p style="font-size:8.3pt; color:#3E3B35;">
          Because app capture leaves original audio playing, routing an app to the <em>same</em> speakers plays it twice.<br />
          <strong>Fix:</strong> Route to a <em>different</em> output (e.g. headphones vs virtual cable), or on Windows click <strong>Windows App Volume</strong> on the yellow warning bar to park the app's default output on a silent cable.
        </p>
      </div>
    </div>

    <div>
      <h3>Keyboard Shortcuts &amp; Power Features</h3>
      <table class="clean-table">
        <thead>
          <tr>
            <th>Action</th>
            <th>Windows 11</th>
            <th>macOS</th>
            <th>Notes</th>
          </tr>
        </thead>
        <tbody>
          <tr>
            <td><strong>Global Safe Mute (Anywhere)</strong></td>
            <td><code>Ctrl + Alt + Shift + M</code></td>
            <td><code>Control + Option + Shift + M</code></td>
            <td>Works system-wide even while games or DAWs are focused</td>
          </tr>
          <tr>
            <td><strong>Quick Safe Mute (In-App)</strong></td>
            <td><code>Alt + M</code></td>
            <td><code>Option + M</code></td>
            <td>Smooth 15 ms click-free silence across all Patch Ribbon outputs</td>
          </tr>
          <tr>
            <td><strong>Switch Simple / Matrix View</strong></td>
            <td><code>Ctrl + M</code></td>
            <td><code>Control + M</code></td>
            <td>Toggles live without interrupting audio streams</td>
          </tr>
          <tr>
            <td><strong>Undo Last Patch / Gain Change</strong></td>
            <td><code>Ctrl + Z</code></td>
            <td><code>Command + Z</code></td>
            <td>Engine-authoritative undo for route edits, deletes &amp; recalls</td>
          </tr>
          <tr>
            <td><strong>Recall / Save Scene Slots 1–6</strong></td>
            <td><code>Alt + 1..6</code> / <code>Ctrl+Shift+1..6</code></td>
            <td><code>Option + 1..6</code> / <code>Ctrl+Shift+1..6</code></td>
            <td>Right-click or Shift-click any scene key to rename or clear</td>
          </tr>
          <tr>
            <td><strong>Reset Fader / Fine Fader Trim</strong></td>
            <td><code>Double-Click</code> / <code>Ctrl + Wheel</code></td>
            <td><code>Double-Click</code> / <code>Ctrl + Wheel</code></td>
            <td>Double-click snaps to <code>0.0 dB</code>; wheel steps <code>±0.5 dB</code> (<code>±0.1 dB</code> w/ Ctrl)</td>
          </tr>
        </tbody>
      </table>
    </div>

    <div class="two-col">
      <div class="card">
        <h3>Quick Troubleshooting</h3>
        <ul class="step-list">
          <li><span class="step-num">!</span><span><strong>Route is live, but Input VFD meter is flat on Windows:</strong> Check if the app is muted in Windows Volume Mixer (Windows silences Process Loopback when muted). Click Patch Ribbon's yellow <strong>Unmute in Windows</strong> button.</span></li>
          <li><span class="step-num">!</span><span><strong>Badge says <code>FEEDBACK BLOCKED</code>:</strong> You patched System Audio or a cable output back into the same device. Pick a separate output device to break the loop.</span></li>
          <li><span class="step-num">!</span><span><strong>Red clip indicator lit:</strong> Click the red clip badge (or <strong>Clear Clips</strong> in the bottom bar) and lower the route fader by 2–4 dB.</span></li>
        </ul>
      </div>

      <div class="card">
        <h3>Saved State &amp; Auto-Start Flag</h3>
        <ul class="step-list">
          <li><span class="step-num">📁</span><span><strong>Windows Config Path:</strong><br /><code>%LOCALAPPDATA%\\PatchRibbon\\state.json</code> (with crash-safe <code>state.json.bak</code> backup).</span></li>
          <li><span class="step-num">📁</span><span><strong>macOS Config Path:</strong><br /><code>~/Library/Application Support/PatchRibbon/state.json</code></span></li>
          <li><span class="step-num">⚡</span><span><strong>Windows Sign-In Auto-Unmute:</strong> By default, restored sessions boot in Safe Mute. Power users creating a Windows Startup shortcut can append <code>--resume-saved-routes</code> (coming in next Windows build) or click <strong>SAFE MUTED</strong> once after sign-in.</span></li>
        </ul>
      </div>
    </div>
  </div>

  <footer class="page-footer">
    <span>Patch Ribbon User Manual · v${version} · Free Desktop Audio Patchbay</span>
    <span>Updates &amp; Support: github.com/AceAchillez/Patch-Ribbon/issues</span>
    <span class="page-num">Page 05 / 05</span>
  </footer>
</section>

</body>
</html>`;

fs.mkdirSync(path.join(root, 'work'), { recursive: true });
const htmlOut = path.join(root, 'work/manual-stage.html');
const pdfOut = path.join(root, 'Patch-Ribbon-User-Manual.pdf');
fs.writeFileSync(htmlOut, html, 'utf8');

const chrome = fs.existsSync('C:/Program Files/Google/Chrome/Application/chrome.exe')
  ? 'C:/Program Files/Google/Chrome/Application/chrome.exe'
  : 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';

const tmpProfile = fs.mkdtempSync(path.join(os.tmpdir(), 'pr-pdf-'));
try {
  const fileUrl = 'file:///' + htmlOut.replace(/\\/g, '/');
  execFileSync(chrome, [
    '--headless=new',
    `--user-data-dir=${tmpProfile}`,
    '--no-first-run',
    '--disable-gpu',
    '--no-pdf-header-footer',
    `--print-to-pdf=${pdfOut}`,
    fileUrl
  ], { stdio: 'pipe', timeout: 20000 });
  console.log('Generated PDF:', pdfOut, fs.statSync(pdfOut).size, 'bytes');
} finally {
  try { fs.rmSync(tmpProfile, { recursive: true, force: true }); } catch (e) {}
}
