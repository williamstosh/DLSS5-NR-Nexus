"""Correlate DEV Frayxel SDK batches with their own GPU retirement and presenter.

The caller supplies decoded events from one verified, loss-free ETW session.
The HUD preference affects the baked-color graph. A separate game UI layer,
a setter return and a displayed frame are independent observations.
"""
from collections import Counter, defaultdict


HUD_KEY = "NRIndependentFGFrayxelHudProtection"
HUD_CAP = 1 << 30  # FXRT_CAP_NEXUS_HUD_PROTECTION
HUD_CAP_083 = 1 << 12  # Reassigned to upstream Vulkan BGRA output in 0.8.4.
EVENTS = frozenset(("FrayxelHudApply", "FrayxelSourceBatch", "FrayxelGpuBatch", "FrayxelNativeGroup"))
FIELDS = frozenset("""
Producer Epoch Sequence FrameId ExpectedPrevious PreviousId CurrentId RequestedPhases ValidMask
SdkResult SdkVersion SdkCaps Quality HudRequested HudSupported HudApplied Reset SeparatedUi
RecordQpc GpuBegin GpuEnd Frequency Accepted SubmittedPhases Generated HistoryAccepted SeparatedGameUi
OnDemand ColorOnly NativeDLSSG Reported Confirmed Result Token
""".split())


def analyze(events, *, pid, provider, start, end, display_groups=(), hot_settings=()):
    """Count only uniquely attributable batches. Retirements can arrive after end."""
    if not 0 < start < end or not pid:
        raise ValueError("Invalid Frayxel capture identity or bounds")
    sources, gpu, native, standalone = (defaultdict(list) for _ in range(4))
    edits, producers, series = [], {}, {}
    issues = Counter()
    for event in events:
        name = event["name"]
        if (event["pid"] != pid or event.get("provider") != provider
                or (name not in EVENTS and name != "StandaloneXeFGStreamline")):
            continue
        p = event["properties"]
        epoch, seq = p.get("Epoch"), p.get("Sequence")
        if name == "StandaloneXeFGStreamline":
            if p.get("OnDemand") == 1 and p.get("ColorOnly") == 1 and p.get("NativeDLSSG") == 0:
                standalone[epoch, seq].append(p)
            continue
        producer = p.get("Producer")
        if not all(type(n) is int and n > 0 for n in (producer, epoch, seq)):
            issues["missing_identity"] += 1
            continue
        key = producer, epoch, seq
        if name == "FrayxelNativeGroup":
            # This FrameId is the game's BackbufferFrameID, not the FXRT serial.
            native[key].append(p)
        elif name == "FrayxelHudApply":
            if start <= event["qpc"] < end:
                edits.append(dict(producer=producers.setdefault(producer, len(producers)+1), epoch=epoch,
                                  sequence=seq, qpc=event["qpc"], requested=p.get("HudRequested"),
                                  applied=p.get("HudApplied"), sdk_result=p.get("SdkResult")))
                if p.get("SdkResult") != 0:
                    issues["setter_rejected"] += 1
        elif type(p.get("FrameId")) is not int or p["FrameId"] <= 0:
            issues["missing_frame_id"] += 1
        elif name == "FrayxelSourceBatch":
            sources[key + (p["FrameId"],)].append(event)
        else:
            gpu[key + (p["FrameId"],)].append(event)

    # StandaloneXeFGStreamline does not carry a producer. Do not guess by time
    # or attribute one callback to both producers when sequence domains overlap.
    owners = Counter((e, s) for _, e, s, _ in sources)
    displayed = Counter((g.get("epoch"), g.get("sequence"), g["token"], len(g["screens"]))
                        for g in display_groups if g.get("epoch") and g.get("sequence"))
    switches = []
    for i, edit in enumerate(hot_settings):
        if edit["key"] != HUD_KEY:
            continue
        stop = hot_settings[i+1]["sent_qpc"] if i+1 < len(hot_settings) else end
        switches.append(dict(requested=edit["value"], receipt_qpc=edit["receipt_qpc"], end_qpc=min(stop, end),
                             model=(edit.get("runtime", {}).get("streamline") or {}).get("installed_model"),
                             observed_groups=0))
    for key, records in sources.items():
        producer, epoch, seq, frame = key
        if len(records) != 1 or len(gpu[key]) > 1:
            issues["ambiguous_batch"] += 1
            continue
        source, = records
        p = source["properties"]
        done = gpu[key][0] if gpu[key] else None
        g = done["properties"] if done else {}
        # Classify complete batches by the SDK command recording, not by the
        # later fence poll, which can run after a live HUD setting change.
        stamp = g.get("RecordQpc") if done else source["qpc"]
        if type(stamp) is not int or (done and not 0 < stamp <= source["qpc"] <= done["qpc"]):
            issues["invalid_clock"] += 1
            continue
        if not start <= stamp < end:
            continue
        caps, quality, requested = p.get("SdkCaps"), p.get("Quality"), p.get("HudRequested")
        supported = None
        if type(caps) is int and p.get("HudSupported") in (0, 1):
            hud_cap = HUD_CAP_083 if p.get("SdkVersion") == 0x00080003 else HUD_CAP
            supported = bool(caps & hud_cap and p["HudSupported"])
        applied = p.get("HudApplied") if supported and p.get("HudApplied") in (0, 1) else None
        state = producer, epoch, p.get("SdkVersion"), caps, quality, requested, supported, applied
        if state not in series:
            series[state] = dict(producer=producers.setdefault(producer, len(producers)+1), epoch=epoch,
                                 sdk_version=p.get("SdkVersion"), sdk_caps=caps, quality=quality,
                                 requested=requested, supported=supported, applied=applied,
                                 records=0, gpu_accepted=0, standalone_groups=0, native_groups=0,
                                 display_groups=0, first_group_qpc=None, last_group_qpc=None)
        row = series[state]
        row["records"] += 1
        n = p.get("RequestedPhases")
        if n == 0 or p.get("Reset") == 1 or p.get("SdkResult") in (1, 2):
            issues["history_or_reset"] += 1
            continue
        if (type(n) is not int or not 1 <= n <= 5 or p.get("SdkResult") != 0 or p.get("Reset") != 0
                or p.get("ValidMask") != (1 << n)-1 or not p.get("PreviousId")
                or p.get("ExpectedPrevious") != p["PreviousId"] or p.get("CurrentId") != frame):
            issues["invalid_source"] += 1
            continue
        if (not done or g.get("Accepted") != 1 or g.get("RequestedPhases") != n
                or g.get("ValidMask") != p["ValidMask"] or quality not in (0, 1, 2) or g.get("Quality") != quality
                or not (g.get("Frequency") and g.get("GpuBegin") and g.get("GpuEnd", 0) > g["GpuBegin"])):
            issues["missing_accepted_gpu_batch"] += 1
            continue
        row["gpu_accepted"] += 1
        if not supported or requested not in (0, 1) or applied != requested:
            issues["unverified_hud"] += 1
            continue

        if key[:3] in native:
            groups = native[key[:3]]
            if (len(groups) != 1 or groups[0].get("Accepted") != 1 or groups[0].get("Generated") != 1
                    or groups[0].get("HistoryAccepted") != 1 or groups[0].get("Reset") != 0
                    or groups[0].get("RequestedPhases") != n or groups[0].get("SubmittedPhases") != n):
                issues["unconfirmed_native"] += 1
                continue
            row["native_groups"] += 1
        else:
            groups = standalone[epoch, seq]
            if (owners[epoch, seq] != 1 or len(groups) != 1 or groups[0].get("Confirmed") != 1
                    or groups[0].get("Result") != 0 or groups[0].get("Reported") != n+1
                    or groups[0].get("RequestedPhases") != n):
                issues["unconfirmed_standalone"] += 1
                continue
            row["standalone_groups"] += 1
            if displayed[epoch, seq, groups[0].get("Token"), n+1] == 1:
                row["display_groups"] += 1
            for switch in switches:
                if (switch["model"] == 3 and switch["requested"] == requested
                        and switch["receipt_qpc"] <= stamp < switch["end_qpc"]):
                    switch["observed_groups"] += 1
        row["first_group_qpc"] = min(stamp, row["first_group_qpc"] or stamp)
        row["last_group_qpc"] = max(stamp, row["last_group_qpc"] or stamp)
    groups = sum(r["standalone_groups"] + r["native_groups"] for r in series.values())
    return dict(available=groups > 0, verified_groups=groups, states=list(series.values()),
                setter_calls=edits, hot_settings=switches, excluded=dict(issues))
