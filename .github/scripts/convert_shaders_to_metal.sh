#!/usr/bin/env bash
# Converts every shader module the engine embeds (the build's ShaderEntries.txt) to Metal with MoltenVK's own converter
# (Homebrew's molten-vk; spirv-cross only if it is missing) and compiles the result with Apple's Metal compiler. No Mac
# with a GPU runs CI, so this is the lower bound of what MoltenVK does at run time: it configures argument buffers and
# resource indices from the pipeline layout, which an offline conversion cannot know (Docs/DeveloperGuide.md, "Shaders").
#
# convert_shaders_to_metal.sh <the build's Strata/EmbeddedShaders folder> <output folder> [--report-only]
# A failure prints "<source file>:1: error: <name>: <converter|metal>: <first lines>", and one c_KnownFailures lists
# "known failure: <name>: <converter|metal>: <first lines>": not an error line, because CI's annotations take the first
# few error lines of the job's logs, and the listed entries would take them all from the job's real failures. Exit 1 on
# a failure not in c_KnownFailures, or when a listed entry now converts and compiles (an entry leaves once it converts;
# entries join only with new shaders or new forms of a listed source that read the bindless table);
# --report-only prints and never fails.
set -u

# The entries the offline conversion refuses whatever compiled them, each with the first error line as its reason. Filled
# from the first run of this step, on the modules of the compiler before Slang: they read the bindless table (set 1, Texture2D u_Textures[]), a
# runtime array MoltenVK places in an argument buffer it configures from the pipeline layout at run time, which the
# offline converter cannot know. Reason of each: "[mvk-error] SPIR-V to MSL conversion error: Runtime sized variables must
# be in device storage argument buffers." The forward pass's field variants (*Field.frag: the same source with
# ST_FORWARD_FIELD, for frames that run global illumination), its rect light forms (*AreaLights.frag and
# *AreaLightsField.frag: ST_AREA_LIGHTS, for frames whose scene has a rect light), the field variants of Ultra's GI
# (*FieldNear.frag: ST_FORWARD_FIELD_NEAR, the near probes), the prepass's light surface forms (*LightSurfaces.frag:
# ST_PREPASS_LIGHT_SURFACES) and the opaque forms' decal twins (*Decals.frag: ST_DECALS, for frames with decals in view) read
# the same table and fail with the same reason, as does the particles' fragment entry (VFX/Particle.frag: their textures
# and normal maps).
c_KnownFailures=(
	GameUI/UIQuad.frag
	Scene/DepthPrepass.frag
	Scene/DepthPrepassNoEntityIDs.frag
	Scene/DepthPrepassNoEntityIDsSurface.frag
	Scene/DepthPrepassNoEntityIDsSurfaceLightSurfaces.frag
	Scene/DepthPrepassNoEntityIDsSurfaceStill.frag
	Scene/DepthPrepassNoEntityIDsVelocity.frag
	Scene/DepthPrepassSurface.frag
	Scene/DepthPrepassSurfaceLightSurfaces.frag
	Scene/DepthPrepassSurfaceStill.frag
	Scene/DepthPrepassVelocity.frag
	Scene/Forward.frag
	Scene/ForwardAreaLights.frag
	Scene/ForwardAreaLightsDecals.frag
	Scene/ForwardAreaLightsField.frag
	Scene/ForwardAreaLightsFieldDecals.frag
	Scene/ForwardAreaLightsFieldNear.frag
	Scene/ForwardAreaLightsFieldNearDecals.frag
	Scene/ForwardDecals.frag
	Scene/ForwardField.frag
	Scene/ForwardFieldDecals.frag
	Scene/ForwardFieldNear.frag
	Scene/ForwardFieldNearDecals.frag
	Scene/ForwardGlass.frag
	Scene/ForwardGlassAreaLights.frag
	Scene/ForwardGlassAreaLightsField.frag
	Scene/ForwardGlassAreaLightsFieldNear.frag
	Scene/ForwardGlassField.frag
	Scene/ForwardGlassFieldNear.frag
	Scene/ForwardGlassNoEntityIDs.frag
	Scene/ForwardGlassNoEntityIDsAreaLights.frag
	Scene/ForwardGlassNoEntityIDsAreaLightsField.frag
	Scene/ForwardGlassNoEntityIDsAreaLightsFieldNear.frag
	Scene/ForwardGlassNoEntityIDsField.frag
	Scene/ForwardGlassNoEntityIDsFieldNear.frag
	Scene/ForwardGlassNoEntityIDsVelocity.frag
	Scene/ForwardGlassNoEntityIDsVelocityAreaLights.frag
	Scene/ForwardGlassNoEntityIDsVelocityAreaLightsField.frag
	Scene/ForwardGlassNoEntityIDsVelocityAreaLightsFieldNear.frag
	Scene/ForwardGlassNoEntityIDsVelocityField.frag
	Scene/ForwardGlassNoEntityIDsVelocityFieldNear.frag
	Scene/ForwardGlassVelocity.frag
	Scene/ForwardGlassVelocityAreaLights.frag
	Scene/ForwardGlassVelocityAreaLightsField.frag
	Scene/ForwardGlassVelocityAreaLightsFieldNear.frag
	Scene/ForwardGlassVelocityField.frag
	Scene/ForwardGlassVelocityFieldNear.frag
	Scene/ForwardTransparent.frag
	Scene/ForwardTransparentAreaLights.frag
	Scene/ForwardTransparentAreaLightsField.frag
	Scene/ForwardTransparentAreaLightsFieldNear.frag
	Scene/ForwardTransparentField.frag
	Scene/ForwardTransparentFieldNear.frag
	Scene/SelectionMask.frag
	Scene/ShadowMask.frag
	VFX/Particle.frag
)

# The entries that trace rays (ray queries, VK_KHR_ray_query), which are left out: MoltenVK offers no ray queries, so no Mac
# ever makes a module of them (GraphicsDeviceInfo::SupportsRayQuery is false there, and what traces has a way without).
# Converting them would show nothing about what a Mac runs. The same names as StrataTests/src/Renderer/RayQueryShaders.h
# (the test suite Renderer.ShaderModules compares them).
c_RayQueryEntries=(
	Debug/TraceRays.comp
	Debug/ShadeRays.comp
	Debug/ShadeRaysField.comp
	Debug/ShadeRaysFieldNear.comp
	RayTracing/PathTrace.comp
	GI/CascadeRays.comp
	GI/CascadeRaysNear.comp
	GI/ProbeOriginRays.comp
	GI/ProbeOriginRaysNear.comp
	GI/ProbeWeightsNearRays.comp
	GI/ProbeWeightsRays.comp
	Effects/TracedReflections.comp
	Effects/TracedReflectionsField.comp
	Effects/TracedReflectionsFieldNear.comp
)

IsRayQueryEntry()
{
	local entry
	for entry in "${c_RayQueryEntries[@]+"${c_RayQueryEntries[@]}"}"; do
		[ "$entry" = "$1" ] && return 0
	done
	return 1
}

IsKnownFailure()
{
	local entry
	for entry in "${c_KnownFailures[@]+"${c_KnownFailures[@]}"}"; do
		[ "$entry" = "$1" ] && return 0
	done
	return 1
}

# ReportFailure <source file> <name> <converter|metal> <first lines>
ReportFailure()
{
	if IsKnownFailure "$2"; then
		echo "known failure: $2: $3: $4"
	else
		echo "$1:1: error: $2: $3: $4"
	fi
}

if [ $# -lt 2 ] || [ $# -gt 3 ] || { [ $# -eq 3 ] && [ "$3" != "--report-only" ]; }; then
	echo "usage: convert_shaders_to_metal.sh <EmbeddedShaders folder> <output folder> [--report-only]" >&2
	exit 2
fi
dir="$1"
out="$2"
reportOnly=0
[ $# -eq 3 ] && reportOnly=1
manifest="$dir/ShaderEntries.txt"
if [ ! -f "$manifest" ]; then
	echo "$manifest:1: error: the shader manifest is missing (configure and build first)"
	exit 1
fi
mkdir -p "$out"

converter=MoltenVKShaderConverter
if ! command -v MoltenVKShaderConverter >/dev/null 2>&1; then
	echo "MoltenVKShaderConverter is not on PATH: converting with spirv-cross"
	if ! command -v spirv-cross >/dev/null 2>&1; then
		brew install spirv-cross || { echo "error: neither MoltenVKShaderConverter nor spirv-cross is available"; exit 1; }
	fi
	converter=spirv-cross
fi
# Homebrew's molten-vk and spirv-cross are not pinned: a new release can change which entries convert (and so fail this
# step with no change in the repository), so the log names the converter's version beside the results.
if [ "$converter" = "MoltenVKShaderConverter" ]; then
	echo "Converter: $(brew list --versions molten-vk 2>/dev/null || echo "MoltenVKShaderConverter, not from Homebrew (version unknown)")"
else
	echo "Converter: spirv-cross $(spirv-cross --revision 2>&1 | head -1)"
fi

# Images with Xcode 26 install the Metal toolchain as a separate component.
if ! xcrun -sdk macosx metal --version >/dev/null 2>&1; then
	echo "The Metal compiler does not run: downloading the Metal toolchain"
	xcodebuild -downloadComponent MetalToolchain
	if ! xcrun -sdk macosx metal --version >/dev/null 2>&1; then
		echo "error: the Metal compiler (xcrun -sdk macosx metal) does not run, also after downloading the Metal toolchain"
		exit 1
	fi
fi
xcrun -sdk macosx metal --version 2>&1 | head -1

total=0
passed=0
leftOut=0
failedNames=()
# Each "<name>|<source file>".
passedEntries=()
while IFS='|' read -r name source stage defines; do
	[ -n "$name" ] || continue
	if IsRayQueryEntry "$name"; then
		echo "left out: $name: it traces rays, which MoltenVK does not offer"
		leftOut=$((leftOut + 1))
		continue
	fi
	total=$((total + 1))
	id=$(printf '%s' "$name" | sed 's/[^A-Za-z0-9_]/_/g')
	module="$dir/$name.spv"
	metal="$out/$id.metal"
	rm -f "$metal" "$out/$id.air"
	if [ "$converter" = "MoltenVKShaderConverter" ]; then
		output=$(MoltenVKShaderConverter -si "$module" -mo "$metal" -mv 3.0 -mp macos -mab -q 2>&1)
		result=$?
	else
		case "$stage" in
			vertex) short=vert ;;
			fragment) short=frag ;;
			compute) short=comp ;;
			*) short="$stage" ;;
		esac
		output=$(spirv-cross --msl --msl-version 30000 --msl-argument-buffers --msl-argument-buffer-tier 1 --entry main \
			--stage "$short" --output "$metal" "$module" 2>&1)
		result=$?
	fi
	if [ "$result" -ne 0 ] || [ ! -s "$metal" ]; then
		ReportFailure "$source" "$name" converter "$(printf '%s\n' "$output" | head -3 | tr '\n' ' ')"
		failedNames+=("$name")
		continue
	fi
	if ! output=$(xcrun -sdk macosx metal -std=metal3.0 -c "$metal" -o "$out/$id.air" 2>&1); then
		ReportFailure "$source" "$name" metal "$(printf '%s\n' "$output" | grep -m 3 -E 'error|warning' | tr '\n' ' ')"
		failedNames+=("$name")
		continue
	fi
	passed=$((passed + 1))
	passedEntries+=("$name|$source")
done < "$manifest"

echo "$passed of $total embedded shaders convert to Metal ($converter) and compile (Metal 3.0); $leftOut left out (ray queries)"

problems=0
for name in "${failedNames[@]+"${failedNames[@]}"}"; do
	if ! IsKnownFailure "$name"; then
		echo "error: $name does not convert or compile, and c_KnownFailures does not list it"
		problems=$((problems + 1))
	fi
done
# An error line with its source file, so that the annotations name a stale entry too.
for entry in "${passedEntries[@]+"${passedEntries[@]}"}"; do
	name="${entry%%|*}"
	if IsKnownFailure "$name"; then
		echo "${entry#*|}:1: error: $name now converts and compiles: remove it from c_KnownFailures"
		problems=$((problems + 1))
	fi
done
if [ "$reportOnly" -eq 1 ]; then
	echo "Report only: $problems problems not counted"
	exit 0
fi
[ "$total" -gt 0 ] && [ "$problems" -eq 0 ]
