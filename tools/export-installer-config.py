#!/usr/bin/env python3
"""Export the NNM configuration contract from Nexus' production declarations.

Historical refs use git show and never change the worktree. A dev export uses the
current files; packaging can provide a frozen ref. Unresolved declarations are
reported, not guessed. This tool edits neither game configuration nor profiles.
"""
import argparse, ast, json, pathlib, re, subprocess
ROOT = pathlib.Path(__file__).resolve().parents[1]
FILES = [
 "dlssnr.hpp","preset_fields.hpp","preset_runtime.hpp","profile_templates.hpp",
 "ui/independent_fg_panel.hpp","ui/hotkey_chord.hpp","ui/controller.hpp","ui/controller_buttons.hpp","fg_route_config.hpp",
 "hdr/config.hpp","sr/video.hpp","sr/policy.hpp","sr/render_size.hpp","bridge/fullscreen_mode.hpp","profile_store.hpp",
 "adaptive_resolution.hpp","foveated_nr_dx12.hpp","temporal/ffx_pacing_settings.hpp",
 "pipeline_preset.hpp","version.h","fg_input.hpp","look_stage.hpp","look_accumulation.hpp","look_accumulation_config.hpp","present_sdr_restore_policy.hpp","present_restore_scope.hpp","temporal/vfg_configuration.hpp","temporal/frayxel_configuration.hpp","temporal_backend_api.hpp","temporal_xefg_pacing_api.hpp","temporal/ffx_pacing_types.hpp","ui/i18n.hpp","ui/theme.hpp","present_hdr_pedestal_policy.hpp","nnm_pipeline_request.hpp",
]
def read(path, ref):
    if not ref: return (ROOT/path).read_text(encoding="utf-8") if (ROOT/path).exists() else ""
    p = subprocess.run(["git","-C",str(ROOT),"show",ref+":"+path],capture_output=True)
    return p.stdout.decode("utf-8") if p.returncode == 0 else ""
def cleaned(s):
    # Preserve literals while stripping comments.
    return re.sub(r'("(?:\\.|[^"\\])*")|//[^\n]*|/\*.*?\*/', lambda m:m[1] or "",s,flags=re.S)
def literals(s):
    s=s.strip()
    if s in ("true","false"): return s=="true"
    if s.startswith('"'):
        try: return json.loads(s)
        except ValueError: return None
    s=s.replace("'","")
    if re.fullmatch(r"0[xX][0-9a-fA-F]+[uUlL]*",s):return int(re.sub(r"[uUlL]+$","",s),16)
    if re.fullmatch(r"[-+]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][-+]?\d+)?[fFuUlL]*",s):
        n=re.sub(r"[fFuUlL]+$","",s); return float(n) if "." in n or "e" in n.lower() or s.lower().endswith("f") else int(n)
    return None
def consts(texts):
    maps={}
    for name,text in texts.items():
        text=cleaned(text)
        vals={}
        for m in re.finditer(r'\bconstexpr\s+(?:const\s+)?[\w:<>]+\s+([A-Za-z_]\w*)\s*(?:\[\])?\s*=\s*([^;{}]+)\s*;',text):
            vals[m[1]]=m[2].strip()
        for m in re.finditer(r'\bconstexpr\s+std::array(?:<[^>]+>)?\s+(\w+)\s*\{([^{}]+)\};',text):
            vals[m[1]+".size()"]=str(len(m[2].split(",")))
        # Enumerators have exact numeric identities if their enum is simple.
        for en in re.finditer(r'enum(?:\s+class|\s+struct)?\s+(\w+)(?:\s*:\s*[\w:]+)?\s*\{([^{}]+)\}',text):
            val=-1
            for item in en[2].split(","):
                m=re.fullmatch(r"\s*(\w+)(?:\s*=\s*(.+?))?\s*",item)
                if not m: continue
                if m[2]:
                    v=literals(m[2])
                    if not isinstance(v,int): val=None
                    else: val=v
                elif val is not None: val+=1
                if val is not None: vals[en[1]+"::"+m[1]]=str(val)
        # Multiple declarations in one constexpr statement, and concrete look::Settings member defaults.
        for m in re.finditer(r'\bconstexpr\s+(?:const\s+)?[\w:<>]+\s+([^;\n]+);',text):
            for part in m[1].split(','):
                q=re.fullmatch(r'\s*(\w+)\s*=\s*([^,]+)',part)
                if q: vals[q[1]]=q[2].strip()
        if name=="temporal/ffx_pacing_types.hpp":
            block=re.search(r'struct Settings\s*\{(.*?)\};',text,re.S)
            if block:
                for q in re.finditer(r'\b[\w:]+\s+(\w+)\s*=\s*([^;]+);',block[1]):vals["kDefaultFfxPacing."+q[1]]=q[2]
        if name=="look_stage.hpp":
            block=re.search(r'struct Settings\s*\{(.*?)\};',text,re.S)
            if block:
                for q in re.finditer(r'\b[\w:]+\s+(\w+)\s*=\s*([^;]+);',block[1]):vals["kLook."+q[1]]=q[2]
        if name=="look_accumulation_config.hpp":
            for i,q in enumerate(re.finditer(r'AccumulationKeys\{([^}]+)\}',text)):
                args=re.findall(r'"[^"\n]+"',q[1])
                if len(args)==8:
                    for k,v in zip(("mode","time","pre_sr"),args[-3:]):vals["kAccumulationKeys["+str(i)+"]."+k]=v
        maps[name]=vals
    return maps
PREFIXES = {
 "defaults":"dlssnr.hpp","profiles":"profile_templates.hpp","presets":"preset_fields.hpp",
 "ui::independent_fg_panel":"ui/independent_fg_panel.hpp","ui::hotkey_chord":"ui/hotkey_chord.hpp","ui::hotkey":"ui/hotkey_chord.hpp","ui::controller":"ui/controller.hpp","adaptive_resolution":"adaptive_resolution.hpp",
 "fg::input":"fg_input.hpp","look":"look_accumulation.hpp","present_sdr_restore":"present_sdr_restore_policy.hpp","temporal_backend::standalone_xefg":"temporal_xefg_pacing_api.hpp","temporal_backend::vfg":"temporal/vfg_configuration.hpp","temporal_backend::frayxel":"temporal/frayxel_configuration.hpp","temporal_backend":"temporal_backend_api.hpp","hdr":"hdr/config.hpp","sr::video":"sr/video.hpp","bridge":"bridge/fullscreen_mode.hpp",
}
def resolve(s,maps,file="dlssnr.hpp",seen=()):
    s=s.strip()
    v=literals(s)
    if v is not None: return v
    if re.fullmatch(r"VK_F([1-9]|1[0-9]|2[0-4])",s):return 0x6f+int(s[4:])
    if s=="NONNUMERIC": return None
    m=re.fullmatch(r"static_cast<[\w:]+>\((.*)\)",s)
    if m: return resolve(m[1],maps,file,seen)
    # Some constexpr aliases are private to the module containing the declaration.
    s=s.replace("'","")
    if not re.fullmatch(r"[\w:.\[\]]+(?:\.size\(\))?",s):
        # Only constant arithmetic from the production declaration; no eval or
        # arbitrary function execution. Recursive symbols are bounded above.
        try:
            token=re.compile(r'0[xX][a-fA-F0-9]+[uUlL]*|\d[\d\']*(?:\.\d*)?[fFuUlL]*|[A-Za-z_][\w:.]*\.size\(\)|[A-Za-z_][\w:.]*')
            def constant(m):
                value=resolve(m[0],maps,file,seen)
                if not isinstance(value,(int,float)):raise ValueError()
                return repr(value)
            expression=token.sub(constant,s)
            if not re.fullmatch(r"[\d.eE+*/%()|&<>\-\s]+",expression):return None
            def calculate(node):
                if isinstance(node,ast.Constant) and isinstance(node.value,(int,float)):return node.value
                if not isinstance(node,ast.BinOp):raise ValueError()
                a,b=calculate(node.left),calculate(node.right)
                if isinstance(node.op,ast.Add):return a+b
                if isinstance(node.op,ast.Sub):return a-b
                if isinstance(node.op,ast.Mult):return a*b
                if isinstance(node.op,ast.Div):return int(a/b) if isinstance(a,int) and isinstance(b,int) else a/b
                if isinstance(node.op,ast.BitOr):return a|b
                if isinstance(node.op,ast.BitAnd):return a&b
                if isinstance(node.op,ast.LShift):return a<<b
                raise ValueError()
            return calculate(ast.parse(expression,mode="eval").body)
        except (ValueError,SyntaxError,TypeError,ZeroDivisionError):return None
    name=s
    if s=="sr::RECOMMENDED_PRESET":file="sr/policy.hpp"; name="RECOMMENDED_PRESET"
    if s.startswith("defaults::kLook."):file="look_stage.hpp"; name=s[len("defaults::"):]
    if s.startswith("look::kAccumulationKeys["):file="look_accumulation_config.hpp"; name=s[len("look::"):]
    for prefix,path in sorted(PREFIXES.items(),key=lambda p:-len(p[0])):
        if name==s and s.startswith(prefix+"::"):
            file=path; name=s[len(prefix)+2:]; break
    token=(file,name)
    if token in seen:return None
    val=maps.get(file,{}).get(name)
    if val is None:
        vals=[(p,vs[name]) for p,vs in maps.items() if name in vs]
        if len(vals)==1: file,val=vals[0]
        else: return None
    return resolve(val,maps,file,seen+(token,))
def get_rules(text):
    text=cleaned(text)
    macro=re.search(r'#define RENODX_DLSS5_PRESET_PASS_RULES\(PASS\)\s*\\\n(.*?)\n\s*static const std::vector<FieldRule>',text,re.S)
    if macro:
        expansion=macro[1].replace("\\\n","")
        text=text[:macro.start()]+text[macro.end():]
        for p in (2,3,4):
            text=text.replace("RENODX_DLSS5_PRESET_PASS_RULES("+str(p)+")",re.sub(r'"NRPass"\s*#PASS\s*"([^"]+)"',lambda m:'"NRPass'+str(p)+m[1]+'"',expansion).replace(".pass = PASS",".pass = "+str(p)))
    return re.findall(r'\{\.key\s*=\s*([^,]+),\s*\.label\s*=\s*"([^"]+)",\s*\.group\s*=\s*"([^"]+)",\s*\.minimum\s*=\s*([^,]+),\s*\.maximum\s*=\s*([^,]+),\s*\.category\s*=\s*FieldRule::(\w+)(?:,\s*\.pass\s*=\s*(\d+))?\s*\}',text,re.S)
def get_settings(text,maps):
    found={}
    for m in re.finditer(r'\{\s*("[-\w.]+"|[\w:.\[\]]+)\s*,\s*&([\w:\[\].]+)\s*,\s*([^,{};]+),\s*SettingEffect::\w+\s*\}',cleaned(text)):
        key=resolve(m[1],maps)
        val=resolve(m[3],maps)
        if isinstance(key,str): found[key]=(m[2],val,m[3].strip())
    return found
def historical_labels(ref, fields):
    # Existing language dictionaries are the authority for labels belonging to
    # an older installed runtime. Do not borrow changed semantics from dev.
    keys = {f[name] for f in fields for name in ("label", "group")}
    keys.update(v for f in fields for v in f.get("choices", {}).values())
    keys.update(("NR Lite", "NR Balanced", "NR Max", "Custom 1", "Custom 2", "Custom 3"))
    literal = r'"(?:\\.|[^"\\])*"'
    def decode(text):
        output = bytearray()
        for fragment in re.findall(literal, text):
            value = fragment[1:-1]
            for piece in re.findall(r'\\x[0-9a-fA-F]{2}|\\.|[^\\]+', value):
                if piece.startswith("\\x"):
                    output.append(int(piece[2:], 16))
                elif piece.startswith("\\"):
                    output.extend({"n":"\n","r":"\r","t":"\t"}.get(piece[1], piece[1]).encode("utf-8"))
                else:
                    output.extend(piece.encode("utf-8"))
        return output.decode("utf-8")
    result = {}
    for code in ("de","fr","es","it","pt-BR","ru","bg","sl","tr","th","ja","ko","zh-Hans","zh-Hant"):
        source = read("ui/lang/" + code + ".hpp", ref)
        translated = {}
        for match in re.finditer(r'\{\s*((?:'+literal+r'\s*)+),\s*((?:'+literal+r'\s*)+)\}', source):
            en = decode(match[1])
            if en in keys:
                translated[en] = decode(match[2])
        result[code] = translated
    return result
def export(ref,version):
    texts={p:read(p,ref) for p in FILES}; maps=consts(texts)
    rules=get_rules(texts["preset_fields.hpp"])
    settings=get_settings(texts["dlssnr.hpp"]+"\n"+texts["preset_runtime.hpp"],maps)
    result=[]; issues=[]
    # Non-Setting adapters are deliberately explicit: absent raw selects runtime detection.
    for key,label,group,lo,hi,category,stage in rules:
        key=resolve(key,maps,"preset_fields.hpp")
        if not isinstance(key,str): issues.append("unresolved key "+label); continue
        # Reflex Boost is an explicit player preference, not part of a
        # portable game/official recipe. The actual Setting still owns the
        # boolean and default; allow the out-of-game editor to save it.
        local_only=category=="EXCLUDED" and key=="NRReflexBoost"
        if local_only: category="GENERAL"
        if category=="EXCLUDED" or group=="Diagnostics": continue
        low=resolve(lo,maps,"preset_fields.hpp"); high=resolve(hi,maps,"preset_fields.hpp")
        binding,default,expr=settings.get(key,("",None,""))
        kind=("boolean" if isinstance(default,bool) else "integer" if isinstance(default,int) else "number" if isinstance(default,float) else "unknown")
        if binding:
            atom=re.search(r'\bstd::atomic(?:_(bool|uint32_t)|\s*<\s*(float|uint32_t|bool)\s*>)\s+'+re.escape(binding.split("::")[-1].split("[")[0])+r'\b',texts["dlssnr.hpp"])
            # Extra pass settings bind into an array of actual struct members,
            # whose atomic type can differ from the numeric fallback literal.
            mask_member=re.fullmatch(r'pass_control_mask\[\d+\]\.([\w]+)',binding)
            if mask_member:
                mask_struct=re.search(r'\bstruct PassControlMask\s*\{(.*?)^\};',texts["dlssnr.hpp"],re.S|re.M)
                atom=re.search(r'\bstd::atomic(?:_(bool|uint32_t)|\s*<\s*(float|uint32_t|bool)\s*>)\s+'+re.escape(mask_member[1])+r'\b',mask_struct[1]) if mask_struct else None
            if atom:
                at=atom[1] or atom[2]
                kind={"bool":"boolean","uint32_t":"integer","float":"number"}[at]
                if at=="bool" and default is not None: default=bool(default)
        adapters={"UiLanguage":("string","auto"),"UiMode":("string","modern"),"UiTheme":("string","cyber_neon"),"UiHudAnchor":("integer",-1),"UiHudOffsetX":("number",0.0),"UiHudOffsetY":("number",0.0),"DedupeMode":("integer",resolve("defaults::kDedupeMode",maps)),"ListStateMode":("integer",resolve("defaults::kListStateMode",maps)),"NRIndependentXeFGStreamline":("unknown",None),"NRIndependentVFGPreferDriverPacing":("unknown",None),"EnableHooks":("integer",None),"DX11Source":("string",None),"ForeignNr":("string",None),"NRPresentHdrPedestalPolicy":("integer",resolve("DEFAULT_POLICY",maps,"present_hdr_pedestal_policy.hpp")),"NRPresentRestoreScope":("integer",resolve("Scope::FINAL_PRESENT_AND_PRE_FG",maps,"present_restore_scope.hpp"))}
        if key in adapters:kind,default=adapters[key]
        if kind=="unknown" or (default is None and key not in ("EnableHooks","DX11Source","ForeignNr")): issues.append(key+" "+expr)
        owner="source" if key=="NRFullscreenMode" else "runtime"
        result.append(dict(key=key,label=label,group=group,scope=category.lower(),stage=int(stage or 0),kind=kind,default=default,min=low,max=high,owner=owner))
        if local_only: result[-1]["shareable"]=False
    # Official presets: extract the actual sparse Template recipe, not a second
    # set of numbers. Conditional statements currently only vary by slot index.
    template=cleaned(texts["profile_templates.hpp"])
    b=re.search(r'inline Json Template\([\s\S]*?auto settings = registered_defaults;(.*?)return settings;',template,re.S)
    template_version=resolve("TEMPLATE_VERSION",maps,"profile_templates.hpp")
    single=template_version==5
    if "MANAGED_PIPELINE_KEYS" in template and not single:raise ValueError("Missing or unsupported profile version")
    if single and not b:raise ValueError("Missing v5 recipe")
    presets={}
    if b:
        def expr_value(expr,i):
            expr=expr.strip()
            if expr.startswith("(") and expr.endswith(")"):expr=expr[1:-1].strip()
            m=re.fullmatch(r'index\s*==\s*(\d+)\s*\?\s*([^:]+)\s*:\s*(.+)',expr,re.S)
            if m:return expr_value(m[2] if int(m[1])==i else m[3],i)
            return resolve(expr,maps,"profile_templates.hpp")
        for i,name in enumerate(("official_lite","official_balanced","official_max")):
            body=b[1]
            if i!=2:body=re.sub(r'if\s*\(index\s*==\s*2\)\s*\{[^{}]*\}',"",body)
            if single:
                body=re.sub(r'if\s*\(index\s*==\s*(\d+)\)\s*\{([^{}]*)\}',lambda m:m[2] if int(m[1])==i else "",body)
            vals={}
            for m in re.finditer(r'settings\["([\w]+)"\]\s*=\s*([^;]+);',body):
                v=expr_value(m[2],i)
                if v is not None: vals[m[1]]=v
                else: issues.append("template "+m[1])
            presets[name]=vals
    # This UI field is deliberately not in the shareable preset table. Its
    # source ownership is expressly declared in bridge/fullscreen_mode.hpp.
    if "NRFullscreenMode" in texts["bridge/fullscreen_mode.hpp"]:
        mode_default = 2 if "FULLSCREEN_AUTO" in texts["bridge/fullscreen_mode.hpp"] else 0
        mode_choices = {"0":"Follow the game","1":"Force borderless fullscreen"}
        if mode_default == 2: mode_choices["2"] = "Auto"
        result.append(dict(key="NRFullscreenMode",label="Fullscreen mode",group="Display",scope="compatibility",stage=0,kind="integer",default=mode_default,min=0,max=max(1,mode_default),owner="source-or-native",choices=mode_choices,shareable=False))
        result.append(dict(key="Bridge.Enabled",label="Bridge enabled",group="Display",scope="compatibility",stage=0,kind="boolean",default=True,min=0,max=1,owner="source",shareable=False))
        result.append(dict(key="Bridge.UpgradeD3D9",label="Prefer Direct3D 9Ex",group="Display",scope="compatibility",stage=0,kind="boolean",default=False,min=0,max=1,owner="source",shareable=False))
    # Stable presentation labels; the underlying numeric identities are checked
    # against the rule bounds and remain sourced from the runtime declarations.
    # The runtime's ParseTheme recognizes the public kThemes only. Historical
    # design candidates are offline preview assets, not valid installer choices.
    public_theme_text=texts["ui/theme.hpp"].split("kDesignCandidates",1)[0]
    choices={"NRPreset":{"1":"Model A","2":"Model B"},
        "NRHookPoint":{"0":"Upscaled","1":"Render","2":"Present"},
        "NRHdrBackend":{"0":"Off","1":"RenoFX","2":"HAnS","3":"TrueHDR"},
        "NRIndependentFGBackend":{"0":"AMD FSR FG","1":"Intel XeSS-FG","2":"NVIDIA VFG","3":"NVIDIA DLSS-MFG"},
        "NRIndependentVFGModel":{"0":"Low","1":"Medium","2":"High"},
        "NRSceneMotionPolicy":{"0":"Auto","1":"Estimated only"},
        "NRPresentGuides":({"0":"Auto","1":"Required","2":"Never"} if "NRSceneMotionPolicy" in texts["preset_fields.hpp"] else {"0":"Optional","1":"Required","2":"Never"}),
        "NRVideoSRMode":{"0":"Off","1":"Fit window or screen","2":"Deblur only"},
        "UiMode":{"modern":"Modern","classic":"Classic"},
        "UiGamepadGlyphTheme":{"0":"Kenney","1":"Nexus hand-drawn"},
        "UiGamepadIcons":{"0":"Auto","1":"Xbox","2":"PlayStation","3":"Switch"},
        "EnableHooks":{"":"Auto","0":"Off","1":"NGX + Streamline","2":"NGX only"},
        "NRPresentHdrPedestalPolicy":{"0":"Legacy","1":"Off (recommended)","2":"Legacy Smooth"},
        "NRPresentSdrRestorePolicy":{"0":"Legacy (inherit SDR restore)","1":"Off (recommended)","2":"Legacy Auto","3":"Legacy Every block","4":"Legacy Smooth"},
        "NRPresentRestoreScope":{"0":"Final Present only","1":"Final Present and pre-FG"},
        "DX11Source":{"":"Auto",**{a:a for a in ("auto","native","foreign","off")}},
        "ForeignNr":{"":"Auto",**{a:a for a in ("yield","observe")}},
        "UiLanguage":dict([("auto","Auto")]+re.findall(r'\{"([\w-]+)",\s*"([^"]+)",\s*(?:lang::\w+|\{\})\}',texts["ui/i18n.hpp"])),
        "UiTheme":dict(re.findall(r'\.slug\s*=\s*"([\w-]+)",\s*\.name\s*=\s*"([^"]+)"',public_theme_text))}
    fields={f["key"]:f for f in result}
    joycon = fields.get("UiGamepadIcons",{}).get("max",0)>=4
    ps4 = fields.get("UiGamepadIcons",{}).get("max",0)>=5
    switch2 = fields.get("UiGamepadIcons",{}).get("max",0)>=6
    if joycon: choices["UiGamepadIcons"].update({"3":"Switch Pro","4":"Joy-Con"})
    if ps4: choices["UiGamepadIcons"].update({"2":"PlayStation 5","5":"PlayStation 4"})
    if switch2: choices["UiGamepadIcons"].update({"6":"Switch 2 Pro"})
    if "UiGamepadMenuChord" in fields:
        # XInput button values are fixed by the Windows SDK; use the actual
        # production kButtons and ButtonName mapping, not the keyboard VK domain.
        bit_names = dict(zip(("DPAD_UP","DPAD_DOWN","DPAD_LEFT","DPAD_RIGHT","START","BACK",
                              "LEFT_THUMB","RIGHT_THUMB","LEFT_SHOULDER","RIGHT_SHOULDER"),
                             (1 << n for n in range(10))))
        bit_names.update(A=0x1000,B=0x2000,X=0x4000,Y=0x8000)
        controller = texts.get("ui/controller_buttons.hpp") or texts["ui/controller.hpp"]
        bit_names = {"XINPUT_GAMEPAD_" + name: value for name,value in bit_names.items()}
        # Nexus stores analog trigger chord bits above XInput's digital WORD.
        # Read their actual production values; older refs have no such bits.
        ext_symbols=r'kLeftTrigger|kRightTrigger|kPaddleLeft1|kPaddleLeft2|kPaddleRight1|kPaddleRight2|kSystemGuide|kSystemShare|kGamepadC'
        for match in re.finditer(r'\b('+ext_symbols+r')\s*=\s*([^;]+);', controller):
            value = literals(match[2])
            if isinstance(value,int): bit_names[match[1]] = value
        valid_bits = re.search(r'\bkButtons\s*=([^;]+);', controller)
        symbols = re.findall(r'XINPUT_GAMEPAD_\w+|'+ext_symbols,valid_bits[1]) if valid_bits else []
        labels = {}
        for symbol, expression in re.findall(r'case (XINPUT_GAMEPAD_\w+|'+ext_symbols+r'): return (.*?);',controller):
            strings = re.findall(r'"([^"]*)"', expression)
            if symbol not in symbols or not strings: continue
            if len(strings)==4: d,b,c,a = strings
            elif len(strings)==3: b,c,a = strings; d=b
            elif len(strings)==2 and "style == 6" in expression: a=b=c=d=strings[1]
            else: a=b=c=d=strings[0]
            labels[bit_names[symbol]] = [a,a,b,c,c,d] if ps4 else [a,a,b,c,c] if joycon else [a,a,b,c]
            if switch2: labels[bit_names[symbol]].append(strings[0] if len(strings)==2 and "style == 6" in expression else c)
        if "kPaddleLeft1" in symbols:
            for key,field in fields.items():
                if key.startswith("UiGamepad") and key.endswith("Chord"): field["max"]=sum(labels)
        if len(labels) != len(symbols) or not labels or sum(labels) > fields["UiGamepadMenuChord"]["max"]:
            raise ValueError("Controller button declarations are incomplete")
        minimum = re.search(r'std::popcount\(buttons\)\s*>=\s*(\d+)', controller)
        if not minimum: raise ValueError("Missing Controller chord minimum")
        for key, field in fields.items():
            if key.startswith("UiGamepad") and key.endswith("Chord"):
                field.update(bindingKind="controller",controllerButtons=labels,minimumButtons=int(minimum[1]))
    for key in ("EnableHooks","DX11Source","ForeignNr"):
        if key in fields: fields[key]["allowAbsent"]=True
    policy_versions = {
        "NRPresentSdrRestorePolicy":("NRPresentSdrRestoreConfigVersion","present_sdr_restore_policy.hpp"),
        "NRPresentHdrPedestalPolicy":("NRPresentHdrPedestalConfigVersion","present_hdr_pedestal_policy.hpp"),
        "NRPresentRestoreScope":("NRPresentRestoreScopeConfigVersion","present_restore_scope.hpp"),
    }
    for key,(version_key,path) in policy_versions.items():
        if key in fields:
            version_number=resolve("CONFIG_VERSION",maps,path)
            if version_number is None: raise ValueError("Unresolved restore version: "+key)
            fields[key].update(versionKey=version_key,versionValue=version_number)
    unified="NRSceneFeed" in fields and "NRDLSSSRMode" in fields
    if unified:
        modes=["Performance","Balanced","Quality","Ultra Performance","Ultra Quality","Native AA / DLAA","Ultra Quality+"]
        choices["NRDLSSSRMode"]=dict(enumerate(["Follow game"]+modes))
        choices["NRDLSSSRQuality"]=dict(enumerate(["Select a mode"]+modes))
        choices["NRFrameGenerationInput"]=dict(enumerate(["Nexus FG","DLSS-G","FSR FG","FSR 3.0 FG","XeSS-FG","Auto"]))
        choices["NRDLSSSRPreset"]={0:"Auto",10:"J",11:"K",12:"L",13:"M"}
        choices["NRMotionEstimator"]={1:"NVIDIA Optical Flow",0:"AMD FidelityFX"}
        choices["NRAmdFlowRefinement"]={0:"Standard refinement",1:"High quality"}
        choices["NRNvofPreset"]=dict(enumerate(["Quality","Balanced","Performance"]))
        choices["NRHookPoint"]={1:"Before SR",0:"After SR",2:"Present"}
        for index in range(2,5):
            choices[f"NRPass{index}Stage"]=dict(enumerate(["Same as previous","Before SR","After SR","Present"]))
        fields["NRIndependentFG"]["group"]="Frame generation"
        shared=re.search(r'\bSHARED_MOTION_KEYS\s*\[\]\s*=\s*\{([^}]+)\}',template)
        if not shared:raise ValueError("Missing Slot motion archive declaration")
        for key in re.findall(r'"(\w+)"',shared[1]):
            if fields[key]["scope"]!="compatibility":raise ValueError("Unexpected motion scope: "+key)
            if single:fields[key].update(slotManaged=True,sharedMotion=True)
            else:fields[key]["slotArchive"]=True
    if single:
        pipeline=re.search(r'\bMANAGED_PIPELINE_KEYS\s*\[\]\s*=\s*\{([^}]+)\}',template)
        fg=re.search(r'\bOFFICIAL_FG_FIELDS\s*\[\]\s*=?\s*\{(.*?)\};',cleaned(texts["pipeline_preset.hpp"]),re.S)
        marker=re.search(r'\bSLOT_CREATOR\s*\[\]\s*=\s*"([^"]+)"',cleaned(read("preset_store.hpp",ref)))
        if not marker or marker[1]!="nr-nexus-slot/5":raise ValueError("Missing v5 Slot creator")
        recommended=resolve("sr::RECOMMENDED_PRESET",maps)
        if not unified or not pipeline or not fg or recommended!=100 or fields["NRDLSSSRPreset"]["max"]!=recommended:
            raise ValueError("Incomplete v5 profile contract")
        modes=re.search(r'\bRECOMMENDED_SR_MODES\s*=?\s*\{([^}]+)\}',template)
        hints=[] if not modes else [literals(item.strip()) for item in modes[1].split(",") if item.strip()]
        if len(hints)!=len(presets) or any(type(i)!=int or not 1<=i<=7 for i in hints):
            raise ValueError("Missing v5 SR size recommendations")
        def rate_keys(name):
            declaration=re.search(r'\b'+name+r'\s*\{([^}]+)\}',cleaned(texts["fg_route_config.hpp"]))
            keys=re.findall(r'"(\w+)"',declaration[1]) if declaration else []
            if not keys:raise ValueError("Missing FG rate keys: "+name)
            return keys
        profile_data=dict(singleProfiles=True,slotCreator=marker[1],recommendedModes=dict(zip(presets,hints)),
                          mfgRateKeys=rate_keys("rate_keys"),localRateKeys=rate_keys("local_rates"))
        choices["NRDLSSSRPreset"][recommended]="Recommended"
        # Streamline is the output method. Its algorithm uses a separate numeric domain.
        models=re.search(r'\bkDlssMfgModels\s*\{([^}]+)\}',cleaned(texts["ui/independent_fg_panel.hpp"]))
        names=re.findall(r'"([^"]+)"',models[1]) if models else []
        if not names or len(names)!=fields["NRDLSSMFGModel"]["max"]+1:
            raise ValueError("Incomplete Streamline algorithm labels")
        choices["NRIndependentFGBackend"]["3"]="NVIDIA Streamline"
        choices["NRDLSSMFGModel"]=dict(enumerate(names))
        fields["NRFrameGenerationInput"]["group"]="FG input (advanced)"
        choices["NRStreamlineLimiter"]={0:"NVIDIA Reflex",1:"NVIDIA driver"}
        choices["NRPresentMVecUnits"]={0:"Auto",1:"UV",2:"px"}
        for key in ("NRDLSSMFGDynamic","NRIndependentVFGDynamic","NRIndependentXeFGDynamic",
                    "NRIndependentVFGDynamicTargetLimit","NRIndependentXeFGDynamicTargetLimit"):
            choices[key]={0:"Off",1:"On"}
        for key in ("NRDLSSMFGMultiplier","NRDLSSMFGDynamicMaximum","NRIndependentVFGMultiplier",
                    "NRIndependentVFGDynamicMaxMultiplier","NRIndependentXeFGDynamicMaxMultiplier","NRIndependentXeFGFrames"):
            # XeFG stores generated frames. The other settings store total output multipliers.
            count=key=="NRIndependentXeFGFrames"
            labels={0:"Auto"} if key=="NRDLSSMFGDynamicMaximum" else {}
            for n in range(1 if count else 2,fields[key]["max"]+1):
                labels[n]=f"{n} ({n+1}x)" if count else f"{n}x"
            choices[key]=labels
        choices["NRAutoFgFallback"]={0:"Off",1:"On"}
        choices["NRPreset"]["0"]="Auto"
        for index in range(2,5):
            choices[f"NRPass{index}Preset"]={0:"Inherit Main Model",1:"Model A",2:"Model B"}
            choices[f"NRPass{index}ResolutionMode"]=dict(enumerate(["Inherit base resolution","Follow input","Fixed scale"]))
        choices["NRAdaptiveResourceStrategy"]=dict(enumerate(["Use preparation mode","Keep compatible model","Reuse upper capacity","Upper capacity on demand"]))
        choices["NRDepthMode"]=dict(enumerate(["Use game NGX flag","Force normal depth","Force inverted depth"]))
        choices["NRAmdAnalysisDetail"]={0:"Standard analysis",1:"Fine analysis"}
        # AMD and NVOF assign opposite IDs to fixed width and source scale.
        choices["NRAmdAnalysisSize"]=dict(enumerate(["Use preset","Half source","Original source","Fixed width","Custom source scale"]))
        choices["NRNvofAnalysisSize"]=dict(enumerate(["Compatible (960 pixels)","Half source","Original source","Custom source scale","Fixed width"]))
        choices["NRNvofOutputGrid"]={4:"4 × 4",2:"2 × 2",1:"1 × 1"}
        for key in re.findall(r'"(\w+)"',pipeline[1]):
            fields[key]["slotManaged"]=True
        metadata=re.search(r'\bSLOT_METADATA_KEYS\s*\[\]\s*=\s*\{([^}]+)\}',template)
        if not metadata:raise ValueError("Missing v5 archive keys")
        archive=set(re.findall(r'"(\w+)"',metadata[1]))
        for f in result:
            if f["key"] in archive and f["key"]!="NRPresentGuides":f["slotArchive"]=True
            if f["scope"] in ("quality","multipass") and f["key"] not in archive:
                f["slotManaged"]=True
        rows=re.findall(r'\{\s*"(\w+)"\s*,\s*(\d+)u?\s*,\s*(\d+)u?\s*,\s*(\d+)u?\s*\}',fg[1])
        if len(rows)!=5 or len(rows)!=fg[1].count("{"):raise ValueError("Incomplete v5 FG recipe")
        for key,*values in rows:
            for recipe,value in zip(presets.values(),values):
                recipe[key]=int(value)
        for key in set(re.findall(r'"(\w+)"',pipeline[1])):
            if fields[key]["group"]=="Frame generation" and key not in presets["official_balanced"]:
                fields[key]["inheritMissing"]=True
        for recipe in presets.values():
            if not all(fields[k].get("slotManaged") for k in recipe) or not {"NeuralUplift","NRSceneFeed","NRUnifiedDLSSSR","NRDLSSSRPreset","NRIndependentFG","NRFrameGenerationInput"}<=recipe.keys():
                raise ValueError("Unsupported or incomplete v5 preset")
        if any(f.get("slotManaged") and f["default"] is None for f in result):
            raise ValueError("Unresolved profile default: "+", ".join(f["key"] for f in result if f.get("slotManaged") and f["default"] is None))
    for f in result:
        # The current contract retains the archived integer without exposing
        # an editor or inventing zero when the INI omits it. Historical
        # releases still declare the active Hook setting.
        if f["key"]=="NRPresentGuides" and f["group"]=="Legacy":
            f.update(scope="internal",default=None)
        elif f["key"] in choices:
            f["choices"]=choices[f["key"]]
        # Each special domain uses the same declaration as preset_ui::ValidateValue
        # and Setting::AcceptsValue. Keeping these rules separate from labels lets
        # old enum values remain readable without making unsupported ones selectable.
        validation=f["key"]
        if validation=="NRIndependentXeFGHighMultiplierPacing":
            f["allowed"]=[int(x) for x in re.findall(r'value == (\d+)',re.search(r'constexpr bool ValidPacing\([^)]*\)\s*\{([^}]+)\}',texts["fg_route_config.hpp"])[1])]
        elif validation=="NRIndependentVFGFlowShortSide":
            arrays=re.findall(r'kVfg(?:Medium|High)FlowSizes\{([^}]+)\}',texts["ui/independent_fg_panel.hpp"])
            f["allowed"]=sorted({int(x) for a in arrays for x in a.split(',') if x.strip().isdigit()})
        elif validation=="NRDLSSSRPreset":
            f["allowed"]=[0,10,11,12,13]+([recommended] if single else [])  # sr/policy.hpp::ValidPreset
        elif validation.startswith("NRDLSSSRRatio") or validation=="NRDLSSSRGlobalRatio":
            f["minNonzero"]=3333  # sr/render_size.hpp::ValidRenderRatio
        elif validation=="NRNvofOutputGrid":f["allowed"]=[1,2,4]
        elif validation=="NRHdrPeakNits":f["minNonzero"]=400
        elif validation=="NRDLSSMFGDynamicMaximum":f["minNonzero"]=2
        elif validation in ("NRDLSSMFGDynamicTarget","NRStreamlineLimitFps"):f["minNonzero"]=20
        elif validation in ("NRAmdAnalysisWidth","NRNvofAnalysisWidth"):f["minNonzero"]=64
    pipeline_request=bool(texts["nnm_pipeline_request.hpp"] and "ConsumeNnmPipelineRequest(runtime)" in texts["dlssnr.hpp"])
    sources={}
    if pipeline_request:
        result.append(dict(key="NNMPipelinePresetRequest",label="Pipeline preset request",group="Pipeline",scope="internal",stage=0,kind="string",default=None,min=None,max=None,owner="runtime"))
        auto=re.search(r'inline presets::Json AutomaticSources\(\)\s*\{\s*return\s*\{(.*?)\};',texts["pipeline_preset.hpp"],re.S)
        if auto:
            for m in re.finditer(r'\{\s*"([\w]+)"\s*,\s*([^}]+)\}',auto[1]):
                v=resolve(m[2],maps)
                if v is not None and (not unified or m[1] in fields and fields[m[1]]["scope"]!="internal"):
                    sources[m[1]]=v
    source_commit=subprocess.check_output(["git","-C",str(ROOT),"rev-parse",ref or "HEAD"],text=True).strip()
    return dict(format="nr-nexus-config-contract",schema=1,version=version,source=ref or "working-tree",sourceCommit=source_commit,configVersion=resolve("kConfigVersion",maps),templateVersion=template_version,**(profile_data if single else {}),fields=result,presets=presets,pipelineRequest=pipeline_request,automaticSources=sources,translations=historical_labels(ref,result) if version=="2.3.0" else {},issues=issues)
def make_cs(docs):
    import base64, gzip
    out=["// SPDX-License-Identifier: MIT","// Generated by tools/export-installer-config.py; do not hand edit.","using System;","using System.Text;","using System.IO;","using System.IO.Compression;","namespace NexusSetup { internal static class NnmGeneratedContract {"," internal static string Get(string version) { switch(version) {"]
    for i,doc in enumerate(docs):
        out.append('case "'+doc["version"]+'": return Unpack(String.Concat(Contract'+str(i)+'));')
    out+=["default:return null; } }"," static string Unpack(string value) { using(var input=new MemoryStream(Convert.FromBase64String(value))) using(var compressed=new GZipStream(input,CompressionMode.Decompress)) using(var reader=new StreamReader(compressed,Encoding.UTF8)) return reader.ReadToEnd(); }"]
    for i,doc in enumerate(docs):
        raw=json.dumps(doc,ensure_ascii=False,separators=(",",":")).encode("utf-8")
        enc=base64.b64encode(gzip.compress(raw,mtime=0)).decode("ascii")
        out.append("static readonly string[] Contract"+str(i)+" = {")
        out.extend(' "'+enc[j:j+4000]+'",' for j in range(0,len(enc),4000))
        out.append("};")
    return "\n".join(out+["} }",""])
def main():
    a=argparse.ArgumentParser()
    a.add_argument("--ref")
    a.add_argument("--version",required=True)
    a.add_argument("--out",type=pathlib.Path)
    a.add_argument("--cs-out",type=pathlib.Path)
    a.add_argument("--include-v230",action="store_true")
    a.add_argument("--report",action="store_true")
    p=a.parse_args(); doc=export(p.ref,p.version)
    if p.report: print("Fields",len(doc["fields"]),"unresolved",len(doc["issues"])); print("\n".join(doc["issues"]))
    elif p.cs_out:
        docs=[export("v2.3.0","2.3.0"),doc] if p.include_v230 else [doc]
        p.cs_out.write_text(make_cs(docs),encoding="utf-8",newline="\n")
    elif p.out:
        p.out.write_text(json.dumps(doc,ensure_ascii=False,indent=2)+"\n",encoding="utf-8",newline="\n")
    else: print(json.dumps(doc,ensure_ascii=False,indent=2))
if __name__=="__main__":main()
