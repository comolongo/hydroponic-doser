/**
 * Hydroponic Matrix - Frontend Application Logic
 * 
 * Architecture: Feature-Based Controllers
 * All logic is strictly grouped by its specific functional domain,
 * bounded safely to specific DOM node namespaces.
 */

// ==========================================
// CORE INFRASTRUCTURE
// ==========================================

const HardwareEvents = {
    _listeners: {},
    on(eventType, callback) {
        if (!this._listeners[eventType]) this._listeners[eventType] = [];
        this._listeners[eventType].push(callback);
    },
    emit(eventType, payload) {
        if (this._listeners[eventType]) {
            this._listeners[eventType].forEach(callback => callback(payload));
        }
    }
};

const HardwareSocket = {
    connection: null,

    init() {
        if (window.location.protocol === "file:") return console.log("Local file mock. Sockets skipped.");

        this.connection = new WebSocket(`ws://${window.location.host}/ws`);

        this.connection.onopen = () => {
            AppFrame.updateConnectionState("CONNECTED", "var(--success)");
        };

        this.connection.onclose = () => {
            AppFrame.updateConnectionState("DISCONNECTED", "var(--danger)");
            setTimeout(() => this.init(), 2000);
        };

        this.connection.onmessage = (event) => {
            try {
                const data = JSON.parse(event.data);
                HardwareEvents.emit(data.type || "state_update", data);
            } catch (e) { console.error("Parse fail:", e); }
        };
    },

    transmit(commandString) {
        if (this.connection && this.connection.readyState === WebSocket.OPEN) {
            this.connection.send(commandString);
        }
    }
};


// ==========================================
// FEATURE MODULES
// ==========================================

const AppFrame = {
    headerNode: document.querySelector('header'),
    navNode: document.querySelector('nav'),
    statusEl: null,

    init() {
        // Telemetry Header Sync
        this.statusEl = this.headerNode.querySelector('#sysStatus');
        const syncStatus = (data) => { if (data.state) this.statusEl.innerText = data.state; };

        HardwareEvents.on("dashboard", syncStatus);
        HardwareEvents.on("state_update", syncStatus);

        // Tab Navigation Logic
        this.navNode.querySelectorAll('.nav-btn').forEach(btn => {
            btn.addEventListener('click', (e) => {
                const viewId = e.currentTarget.getAttribute('data-view');
                document.querySelectorAll('.tab-content').forEach(el => el.classList.add('hidden'));
                this.navNode.querySelectorAll('.nav-btn').forEach(b => b.classList.remove('active'));
                document.getElementById(viewId).classList.remove('hidden');
                e.currentTarget.classList.add('active');
            });
        });
    },

    updateConnectionState(textStr, colorCode) {
        if (!this.statusEl) return;
        this.statusEl.innerText = textStr;
        this.statusEl.style.color = colorCode;
    }
};

const SetupWizard = {
    rootNode: document.getElementById('setupModal'),

    init() {
        // Modal is now just a welcome screen
        HardwareEvents.on("state_update", (data) => {
            if (data.state === "SETUP_NEEDED") this.display();
            else this.rootNode.classList.add('hidden');
        });
    },

    display() {
        this.rootNode.classList.remove('hidden');
    }
};

const RelayOverrides = {
    rootNode: document.getElementById('overrides'),

    init() {
        this.rootNode.querySelectorAll('[data-trigger-on]').forEach(btn => {
            const relayOnCmd = btn.getAttribute('data-trigger-on');
            const relayOffCmd = btn.getAttribute('data-trigger-off');

            const pressDown = () => {
                btn.classList.add('active-relay');
                HardwareSocket.transmit("CMD:" + relayOnCmd);
            };

            const pressUp = () => {
                btn.classList.remove('active-relay');
                HardwareSocket.transmit("CMD:" + relayOffCmd);
            };

            btn.addEventListener('mousedown', pressDown);
            btn.addEventListener('mouseup', pressUp);
            btn.addEventListener('mouseleave', pressUp);

            btn.addEventListener('touchstart', (e) => { e.preventDefault(); pressDown(); });
            btn.addEventListener('touchend', (e) => { e.preventDefault(); pressUp(); });
        });

        HardwareEvents.on("relay_timeout", () => {
            this.rootNode.querySelectorAll('.active-relay').forEach(btn => btn.classList.remove('active-relay'));
        });

        // Timed Control Listeners
        const haltInletBtn = this.rootNode.querySelector('#btn-halt-inlet-timed');
        const openDrainBtn = this.rootNode.querySelector('#btn-open-drain-timed');
        const durationInput = this.rootNode.querySelector('#valveDuration');
        
        let localTimers = { INLET: 0, DRAIN: 0 };
        let smoothingInterval = null;

        const triggerTimed = (pinId, btn) => {
            // Fix: If already running, sending 0 will cancel
            if (localTimers[pinId] > 0) {
                 HardwareSocket.transmit(`CMD:VALVE_TIMED:${pinId}:0`);
                 return;
            }

            const val = parseFloat(durationInput.value);
            const minutes = isNaN(val) ? 5 : val; // Fixed: 0 is now allowed
            const seconds = Math.floor(minutes * 60);
            
            HardwareSocket.transmit(`CMD:VALVE_TIMED:${pinId}:${seconds}`);
        };

        if (haltInletBtn) haltInletBtn.addEventListener('click', () => triggerTimed("INLET", haltInletBtn));
        if (openDrainBtn) openDrainBtn.addEventListener('click', () => triggerTimed("DRAIN", openDrainBtn));

        // Start local smoothing (ticks every 1s)
        if (!smoothingInterval) {
            smoothingInterval = setInterval(() => {
                if (localTimers.INLET > 0) localTimers.INLET--;
                if (localTimers.DRAIN > 0) localTimers.DRAIN--;
                updateButtonDisplays(); // Manual refresh
            }, 1000);
        }

        const formatTime = (sec) => {
            const m = Math.floor(sec / 60);
            const s = sec % 60;
            return `${m}:${s < 10 ? '0' : ''}${s}`;
        };

        const updateButtonDisplays = () => {
             if (haltInletBtn) {
                if (localTimers.INLET > 0) {
                    haltInletBtn.classList.add('active-relay');
                    haltInletBtn.innerText = `HALTING (${formatTime(localTimers.INLET)})`;
                } else {
                    haltInletBtn.classList.remove('active-relay');
                    haltInletBtn.innerText = "Halt Inlet (Timed)";
                }
            }
            if (openDrainBtn) {
                if (localTimers.DRAIN > 0) {
                    openDrainBtn.classList.add('active-relay');
                    openDrainBtn.innerText = `DRAINING (${formatTime(localTimers.DRAIN)})`;
                } else {
                    openDrainBtn.classList.remove('active-relay');
                    openDrainBtn.innerText = "Open Drain (Timed)";
                }
            }
        };

        // Resync countdowns from hardware official clock
        HardwareEvents.on("dashboard", (data) => {
            localTimers.INLET = data.inletTimedRemaining || 0;
            localTimers.DRAIN = data.drainTimedRemaining || 0;
            updateButtonDisplays();
        });
    }
};

const SettingsPanel = {
    rootNode: document.getElementById('settings'),

    init() {
        this.rootNode.querySelector('#btn-save-settings').addEventListener('click', () => this.save());
        this.rootNode.querySelector('#btn-reset-cycle').addEventListener('click', () => {
            if (confirm("Confirm: Reset all history and start a new Grow Cycle?")) {
                HardwareSocket.transmit("RESET_CYCLE:1");
            }
        });

        // Sync settings fields from hardware updates
        HardwareEvents.on("dashboard", (data) => {
            const fields = [
                'title', 'webhook', 'targetEmail', 'sampleRate',
                'manualTimeout', 'refreshDays', 'stabilizeMin',
                'calN', 'calP', 'calK', 'calPH',
                'baseN', 'baseP', 'baseK'
            ];

            fields.forEach(key => {
                const el = this.rootNode.querySelector(`#conf${key.charAt(0).toUpperCase() + key.slice(1)}`);
                if (el && data[key] !== undefined && document.activeElement !== el) {
                    el.value = data[key];
                }
            });
        });

        HardwareEvents.on("config_saved", () => {
            const btn = this.rootNode.querySelector('#btn-save-settings');
            const oldText = btn.innerText;
            btn.innerText = "Settings Saved!";
            btn.style.backgroundColor = "var(--success)";
            setTimeout(() => {
                btn.innerText = oldText;
                btn.style.backgroundColor = "";
            }, 2000);
        });
    },

    save() {
        const titleEl = this.rootNode.querySelector('#confTitle');
        if (!titleEl.value.trim()) {
            titleEl.classList.add('input-error');
            titleEl.focus();
            alert("Please provide a Grow Cycle Title to start the system.");
            return;
        }
        titleEl.classList.remove('input-error');

        const payload = {
            title: titleEl.value,
            webhook: this.rootNode.querySelector('#confWebhookUrl').value.trim(),
            targetEmail: this.rootNode.querySelector('#confTargetEmail').value.trim(),
            sampleRate: parseFloat(this.rootNode.querySelector('#confSampleRate').value),
            manualTimeout: parseFloat(this.rootNode.querySelector('#confManualTimeout').value),
            refreshDays: parseFloat(this.rootNode.querySelector('#confRefreshDays').value),
            stabilizeMin: parseFloat(this.rootNode.querySelector('#confStabilizeMin').value),
            calN: parseFloat(this.rootNode.querySelector('#confCalN').value),
            calP: parseFloat(this.rootNode.querySelector('#confCalP').value),
            calK: parseFloat(this.rootNode.querySelector('#confCalK').value),
            calPH: parseFloat(this.rootNode.querySelector('#confCalPH').value),
            baseN: parseFloat(this.rootNode.querySelector('#confBaseN').value),
            baseP: parseFloat(this.rootNode.querySelector('#confBaseP').value),
            baseK: parseFloat(this.rootNode.querySelector('#confBaseK').value)
        };
        HardwareSocket.transmit(`SAVE_CONFIG:${JSON.stringify(payload)}`);
    }
};

const Dashboard = {
    rootNode: document.getElementById('dashboard'),
    chartInstance: null,

    init() {
        // Pre-cache DOM lookups situated strictly inside Dashboard HTML section
        const valEC = this.rootNode.querySelector('#valEC');
        const valPH = this.rootNode.querySelector('#valPH');
        const tgtEC = this.rootNode.querySelector('#valEC_tgt');
        const tgtPH = this.rootNode.querySelector('#valPH_tgt');

        HardwareEvents.on("dashboard", (data) => {
            if (valEC) valEC.innerText = parseFloat(data.ec).toFixed(2);
            if (valPH) valPH.innerText = parseFloat(data.ph).toFixed(2);
            if (tgtEC) tgtEC.innerText = `Target: ${parseFloat(data.targetEC || 0).toFixed(2)}`;
            if (tgtPH) tgtPH.innerText = `Target: ${parseFloat(data.targetPH || 0).toFixed(2)}`;

            // Sync Header State
            if (data.title) {
                document.getElementById('currentCycleTitle').innerText = data.title;
            }
        });

        setTimeout(() => this.renderChart(), 500);
    },

    async renderChart() {
        try {
            if (window.location.protocol === "file:") return;

            const response = await fetch('/history.log');
            const textData = await response.text();
            const tableRows = textData.trim().split('\n');
            let labels = [], ecData = [], phData = [];

            tableRows.forEach((row, index) => {
                try {
                    let payload = JSON.parse(row);
                    labels.push(`Event ${index + 1}`);
                    ecData.push(payload.ec);
                    phData.push(payload.ph);
                } catch (e) { }
            });

            const countLabel = this.rootNode.querySelector('#chartLabel');
            if (countLabel) countLabel.innerText = `${tableRows.length} Logged Events`;

            const ctx = this.rootNode.querySelector('#historyChart').getContext('2d');
            if (this.chartInstance) this.chartInstance.destroy();

            this.chartInstance = new Chart(ctx, {
                type: 'line',
                data: {
                    labels: labels,
                    datasets: [
                        { label: 'EC (mS/cm)', data: ecData, borderColor: '#38bdf8', tension: 0.4, yAxisID: 'y' },
                        { label: 'pH', data: phData, borderColor: '#a78bfa', tension: 0.4, yAxisID: 'y1' }
                    ]
                },
                options: {
                    responsive: true, maintainAspectRatio: false, elements: { point: { radius: 0 } },
                    scales: {
                        x: { display: false },
                        y: { type: 'linear', display: true, position: 'left', grid: { color: 'rgba(255,255,255,0.05)' } },
                        y1: { type: 'linear', display: true, position: 'right', grid: { drawOnChartArea: false } }
                    },
                    plugins: { legend: { position: 'top', labels: { color: '#fff' } } }
                }
            });
        } catch (err) {
            const errorLabel = this.rootNode.querySelector('#chartLabel');
            if (errorLabel) errorLabel.innerText = "Awaiting Initial Data";
        }
    }
};


// ==========================================
// APPLICATION BOOTSTRAP
// ==========================================
window.onload = () => {
    HardwareSocket.init();
    AppFrame.init();
    SetupWizard.init();
    RelayOverrides.init();
    SettingsPanel.init();
    Dashboard.init();
};
