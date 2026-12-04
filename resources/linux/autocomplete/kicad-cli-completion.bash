# kicad-cli bash completion

_kicad_cli_subcommands()
{
    case "$1" in
        "") echo "api-server fp gerber import jobset mergetool pcb project sch sym version" ;;
        "fp") echo "diff downgrade export upgrade" ;;
        "fp export") echo "svg" ;;
        "gerber") echo "convert diff info" ;;
        "gerber convert") echo "png" ;;
        "jobset") echo "run" ;;
        "pcb") echo "diff downgrade drc export import render upgrade" ;;
        "pcb export") echo "3dpdf bom brep drill dxf gencad gerbers glb hpgl hyperlynx idf ipc2581 ipcd356 odb pdf ply png pos ps specctra stackup stats step stl stpz svg u3d vrml xao" ;;
        "project") echo "downgrade" ;;
        "sch") echo "diff downgrade erc export import upgrade" ;;
        "sch export") echo "bom dxf hpgl netlist pdf png ps python-bom svg" ;;
        "sym") echo "diff downgrade export upgrade" ;;
        "sym export") echo "svg" ;;
    esac
}

_kicad_cli()
{
    local cur prev words cword
    if type _init_completion >/dev/null 2>&1; then
    _init_completion || return
    else
        COMPREPLY=()
        cur="${COMP_WORDS[COMP_CWORD]}"
        prev="${COMP_WORDS[COMP_CWORD-1]}"
        words=("${COMP_WORDS[@]}")
        cword=$COMP_CWORD
    fi

    local cmd_str=""

    # Stop at the first positional so a file name does not extend the command
    for ((i=1; i < cword; i++)); do
        if [[ "${words[i]}" == -* ]]; then
            continue
        fi

        case " $(_kicad_cli_subcommands "$cmd_str") " in
            *" ${words[i]} "*) cmd_str="${cmd_str:+$cmd_str }${words[i]}" ;;
            *) break ;;
        esac
    done

    case "$cmd_str" in
        "")
            COMPREPLY=( $(compgen -W "api-server fp gerber import jobset mergetool pcb project sch sym version --help --version -h -v" -- "$cur") )
            return 0
            ;;
        "api-server")
            COMPREPLY=( $(compgen -W "--help --socket -h" -- "$cur") )
            return 0
            ;;
        "fp")
            COMPREPLY=( $(compgen -W "diff downgrade export upgrade --help -h" -- "$cur") )
            return 0
            ;;
        "fp diff")
            COMPREPLY=( $(compgen -W "--exit-code-only --format --help --output -h -o" -- "$cur") )
            return 0
            ;;
        "fp downgrade")
            COMPREPLY=( $(compgen -W "--drop-approximations --dry-run --force --help --output --report --target -h -o" -- "$cur") )
            return 0
            ;;
        "fp export")
            COMPREPLY=( $(compgen -W "svg --help -h" -- "$cur") )
            return 0
            ;;
        "fp export svg")
            COMPREPLY=( $(compgen -W "--black-and-white --cdnp --crossout-DNP-footprints-on-fab-layers --define-var --footprint --fp --hdnp --help --hide-DNP-footprints-on-fab-layers --layers --output --sdnp --sketch-DNP-footprints-on-fab-layers --sketch-pad-numbers --sketch-pads-on-fab-layers --sp --spn --theme -D -h -l -o -t" -- "$cur") )
            return 0
            ;;
        "fp upgrade")
            COMPREPLY=( $(compgen -W "--force --help --output -h -o" -- "$cur") )
            return 0
            ;;
        "gerber")
            COMPREPLY=( $(compgen -W "convert diff info --help -h" -- "$cur") )
            return 0
            ;;
        "gerber convert")
            COMPREPLY=( $(compgen -W "png --help -h" -- "$cur") )
            return 0
            ;;
        "gerber convert png")
            COMPREPLY=( $(compgen -W "--background --dpi --foreground --height --help --no-antialias --origin-x --origin-y --output --strict --transparent --units --width --window-height --window-width -h -o" -- "$cur") )
            return 0
            ;;
        "gerber diff")
            COMPREPLY=( $(compgen -W "--dpi --exit-code-only --format --help --no-align --no-antialias --output --strict --tolerance --transparent -h -o" -- "$cur") )
            return 0
            ;;
        "gerber info")
            COMPREPLY=( $(compgen -W "--area --format --help --strict --units -h" -- "$cur") )
            return 0
            ;;
        "import")
            COMPREPLY=( $(compgen -W "--help --layer-map --output -h -o" -- "$cur") )
            return 0
            ;;
        "jobset")
            COMPREPLY=( $(compgen -W "run --help -h" -- "$cur") )
            return 0
            ;;
        "jobset run")
            COMPREPLY=( $(compgen -W "--file --help --output --stop-on-error -f -h" -- "$cur") )
            return 0
            ;;
        "mergetool")
            COMPREPLY=( $(compgen -W "--help --output -h -o" -- "$cur") )
            return 0
            ;;
        "pcb")
            COMPREPLY=( $(compgen -W "diff downgrade drc export import render upgrade --help -h" -- "$cur") )
            return 0
            ;;
        "pcb diff")
            COMPREPLY=( $(compgen -W "--exit-code-only --format --help --output -h -o" -- "$cur") )
            return 0
            ;;
        "pcb downgrade")
            COMPREPLY=( $(compgen -W "--drop-approximations --dry-run --force --help --libraries --output --report --target --variant -h -o" -- "$cur") )
            return 0
            ;;
        "pcb drc")
            COMPREPLY=( $(compgen -W "--all-track-errors --define-var --exit-code-violations --format --help --output --refill-zones --save-board --schematic-parity --severity-all --severity-error --severity-exclusions --severity-warning --units --variant -D -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export")
            COMPREPLY=( $(compgen -W "3dpdf bom brep drill dxf gencad gerbers glb hpgl hyperlynx idf ipc2581 ipcd356 odb pdf ply png pos ps specctra stackup stats step stl stpz svg u3d vrml xao --help -h" -- "$cur") )
            return 0
            ;;
        "pcb export 3dpdf")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export bom")
            COMPREPLY=( $(compgen -W "--exclude-dnp --field-delimiter --fields --filter --filter-scope --format-preset --group-by --help --include-byte-order-mark --include-excluded-from-bom --keep-line-breaks --keep-tabs --labels --output --preset --ref-delimiter --ref-range-delimiter --sort-asc --sort-field --string-delimiter --variant -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export brep")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export drill")
            COMPREPLY=( $(compgen -W "--drill-origin --excellon-min-header --excellon-mirror-y --excellon-oval-format --excellon-separate-th --excellon-units --excellon-zeros-format --format --generate-map --generate-report --generate-tenting --gerber-precision --help --map-format --output --report-path -h -o -u" -- "$cur") )
            return 0
            ;;
        "pcb export dxf")
            COMPREPLY=( $(compgen -W "--cdnp --check-zones --cl --common-layers --crossout-DNP-footprints-on-fab-layers --define-var --drawing-sheet --drill-shape-opt --erd --ev --exclude-refdes --exclude-value --hdnp --help --hide-DNP-footprints-on-fab-layers --ibt --include-border-title --layers --mode-multi --mode-single --ou --output --output-units --scale --sdnp --sketch-DNP-footprints-on-fab-layers --sketch-pad-numbers --sketch-pads-on-fab-layers --sp --spn --subtract-soldermask --uc --udo --use-contours --use-drill-origin --variant -D -h -l -o" -- "$cur") )
            return 0
            ;;
        "pcb export gencad")
            COMPREPLY=( $(compgen -W "--define-var --flip-bottom-pads --help --output --store-origin-coord --unique-footprints --unique-pins --use-drill-origin -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export gerbers")
            COMPREPLY=( $(compgen -W "--board-plot-params --cdnp --check-zones --cl --common-layers --crossout-DNP-footprints-on-fab-layers --define-var --disable-aperture-macros --drawing-sheet --erd --ev --exclude-refdes --exclude-value --hdnp --help --hide-DNP-footprints-on-fab-layers --ibt --include-border-title --layers --no-netlist --no-protel-ext --no-x2 --output --precision --sdnp --sketch-DNP-footprints-on-fab-layers --sketch-pad-numbers --sketch-pads-on-fab-layers --sp --spn --subtract-soldermask --use-drill-file-origin --variant -D -h -l -o" -- "$cur") )
            return 0
            ;;
        "pcb export glb")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export hpgl")
            COMPREPLY=( $(compgen -W "--help --output -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export hyperlynx")
            COMPREPLY=( $(compgen -W "--define-var --help --output -D -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export idf")
            COMPREPLY=( $(compgen -W "--define-var --explicit-height --help --no-dnp --no-unspecified --origin --output --part-number-field --units --user-origin-x --user-origin-y -D -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export ipc2581")
            COMPREPLY=( $(compgen -W "--bom-col-dist --bom-col-dist-pn --bom-col-int-id --bom-col-mfg --bom-col-mfg-pn --bom-rev --check-zones --compress --data-set --define-var --drawing-sheet --help --mode --net-names --output --precision --ref-des --sections --units --variant --version -D -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export ipcd356")
            COMPREPLY=( $(compgen -W "--help --output -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export odb")
            COMPREPLY=( $(compgen -W "--bom-col-mfg-pn --check-zones --compression --data-set --define-var --drawing-sheet --help --net-names --origin --output --precision --product-name --sections --units --variant --variant-packaging -D -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export pdf")
            COMPREPLY=( $(compgen -W "--bg-color --black-and-white --cdnp --check-zones --cl --common-layers --crossout-DNP-footprints-on-fab-layers --define-var --drawing-sheet --drill-shape-opt --erd --ev --exclude-refdes --exclude-value --hdnp --help --hide-DNP-footprints-on-fab-layers --ibt --include-border-title --layers --mirror --mode-multipage --mode-separate --mode-single --negative --no-property-popups --output --scale --sdnp --sketch-DNP-footprints-on-fab-layers --sketch-pad-numbers --sketch-pads-on-fab-layers --sp --spn --subtract-soldermask --theme --variant -D -h -l -m -n -o -t" -- "$cur") )
            return 0
            ;;
        "pcb export ply")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export png")
            COMPREPLY=( $(compgen -W "--black-and-white --cdnp --check-zones --cl --common-layers --crossout-DNP-footprints-on-fab-layers --define-var --dpi --drawing-sheet --drill-shape-opt --hdnp --help --hide-DNP-footprints-on-fab-layers --ibt --include-border-title --layers --mirror --negative --no-antialias --output --scale --sdnp --sketch-DNP-footprints-on-fab-layers --sketch-pad-numbers --sketch-pads-on-fab-layers --sp --spn --subtract-soldermask --theme --use-theme-background --variant -D -h -l -m -n -o -t" -- "$cur") )
            return 0
            ;;
        "pcb export pos")
            COMPREPLY=( $(compgen -W "--bottom-negate-x --exclude-bom --exclude-dnp --exclude-fp-th --format --gerber-board-edge --help --output --side --smd-only --units --use-drill-file-origin --variant -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export ps")
            COMPREPLY=( $(compgen -W "--black-and-white --cdnp --check-zones --cl --common-layers --crossout-DNP-footprints-on-fab-layers --define-var --drawing-sheet --drill-shape-opt --erd --ev --exclude-refdes --exclude-value --force-a4 --hdnp --help --hide-DNP-footprints-on-fab-layers --ibt --include-border-title --layers --mirror --mode-multi --mode-single --negative --output --scale --sdnp --sketch-DNP-footprints-on-fab-layers --sketch-pad-numbers --sketch-pads-on-fab-layers --sp --spn --subtract-soldermask --theme --track-width-correction --variant --x-scale-factor --y-scale-factor -A -C -D -X -Y -h -l -m -n -o -t" -- "$cur") )
            return 0
            ;;
        "pcb export specctra")
            COMPREPLY=( $(compgen -W "--define-var --help --output -D -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export stackup")
            COMPREPLY=( $(compgen -W "--exclude-board-options --exclude-color --exclude-epsilon-r --exclude-finish --exclude-loss-tangent --exclude-material --exclude-thickness --format --help --output --units -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export stats")
            COMPREPLY=( $(compgen -W "--exclude-footprints-without-pads --format --help --output --subtract-holes-from-board --subtract-holes-from-copper --units -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export step")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-optimize-step --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export stl")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export stpz")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-optimize-step --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export svg")
            COMPREPLY=( $(compgen -W "--black-and-white --cdnp --check-zones --cl --common-layers --crossout-DNP-footprints-on-fab-layers --define-var --drawing-sheet --drill-shape-opt --exclude-drawing-sheet --fit-page-to-board --hdnp --help --hide-DNP-footprints-on-fab-layers --layers --mirror --mode-multi --mode-single --negative --output --page-size-mode --scale --sdnp --sketch-DNP-footprints-on-fab-layers --sketch-pad-numbers --sketch-pads-on-fab-layers --sp --spn --subtract-soldermask --theme --variant -D -h -l -m -n -o -t" -- "$cur") )
            return 0
            ;;
        "pcb export u3d")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export vrml")
            COMPREPLY=( $(compgen -W "--define-var --force --help --models-dir --models-relative --no-dnp --no-unspecified --output --units --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb export xao")
            COMPREPLY=( $(compgen -W "--board-only --component-filter --cut-vias-in-body --define-var --drill-origin --fill-all-vias --force --fuse-shapes --grid-origin --help --include-inner-copper --include-pads --include-silkscreen --include-soldermask --include-tracks --include-zones --min-distance --net-filter --no-board-body --no-components --no-dnp --no-extra-pad-thickness --no-unspecified --output --subst-models --user-origin --variant -D -f -h -o" -- "$cur") )
            return 0
            ;;
        "pcb import")
            COMPREPLY=( $(compgen -W "--format --help --layer-map --output --report-file --report-format -h -o" -- "$cur") )
            return 0
            ;;
        "pcb render")
            COMPREPLY=( $(compgen -W "--background --define-var --floor --height --help --light-bottom --light-camera --light-side --light-side-elevation --light-top --output --pan --perspective --pivot --preset --quality --rotate --side --use-board-stackup-colors --variant --width --zoom -D -h -o -w" -- "$cur") )
            return 0
            ;;
        "pcb upgrade")
            COMPREPLY=( $(compgen -W "--force --help -h" -- "$cur") )
            return 0
            ;;
        "project")
            COMPREPLY=( $(compgen -W "downgrade --help -h" -- "$cur") )
            return 0
            ;;
        "project downgrade")
            COMPREPLY=( $(compgen -W "--drop-approximations --dry-run --force --help --output --report --report-json --target --variant -h -o" -- "$cur") )
            return 0
            ;;
        "sch")
            COMPREPLY=( $(compgen -W "diff downgrade erc export import upgrade --help -h" -- "$cur") )
            return 0
            ;;
        "sch diff")
            COMPREPLY=( $(compgen -W "--exit-code-only --format --help --output -h -o" -- "$cur") )
            return 0
            ;;
        "sch downgrade")
            COMPREPLY=( $(compgen -W "--drop-approximations --dry-run --force --help --libraries --output --report --target --variant -h -o" -- "$cur") )
            return 0
            ;;
        "sch erc")
            COMPREPLY=( $(compgen -W "--define-var --exit-code-violations --format --help --output --severity-all --severity-error --severity-exclusions --severity-warning --units -D -h -o" -- "$cur") )
            return 0
            ;;
        "sch export")
            COMPREPLY=( $(compgen -W "bom dxf hpgl netlist pdf png ps python-bom svg --help -h" -- "$cur") )
            return 0
            ;;
        "sch export bom")
            COMPREPLY=( $(compgen -W "--exclude-dnp --field-delimiter --fields --filter --filter-scope --format-preset --group-by --help --include-byte-order-mark --include-excluded-from-bom --keep-line-breaks --keep-tabs --labels --output --preset --ref-delimiter --ref-range-delimiter --sort-asc --sort-field --string-delimiter --variant -h -o" -- "$cur") )
            return 0
            ;;
        "sch export dxf")
            COMPREPLY=( $(compgen -W "--black-and-white --default-font --define-var --draw-hop-over --drawing-sheet --exclude-drawing-sheet --help --output --pages --theme --variant -D -b -e -h -o -t" -- "$cur") )
            return 0
            ;;
        "sch export hpgl")
            COMPREPLY=( $(compgen -W "--black-and-white --default-font --define-var --draw-hop-over --drawing-sheet --exclude-drawing-sheet --help --origin --output --pages --pen-size --theme --variant -D -b -e -h -o -p -r -t" -- "$cur") )
            return 0
            ;;
        "sch export netlist")
            COMPREPLY=( $(compgen -W "--format --help --output --variant -h -o" -- "$cur") )
            return 0
            ;;
        "sch export pdf")
            COMPREPLY=( $(compgen -W "--black-and-white --default-font --define-var --draw-hop-over --drawing-sheet --exclude-drawing-sheet --exclude-pdf-hierarchical-links --exclude-pdf-metadata --exclude-pdf-property-popups --help --no-background-color --output --pages --theme --variant -D -b -e -h -n -o -t" -- "$cur") )
            return 0
            ;;
        "sch export png")
            COMPREPLY=( $(compgen -W "--black-and-white --default-font --define-var --dpi --draw-hop-over --drawing-sheet --exclude-drawing-sheet --help --no-antialias --no-background-color --output --pages --theme --variant -D -b -e -h -n -o -t" -- "$cur") )
            return 0
            ;;
        "sch export ps")
            COMPREPLY=( $(compgen -W "--black-and-white --default-font --define-var --draw-hop-over --drawing-sheet --exclude-drawing-sheet --help --no-background-color --output --pages --theme --variant -D -b -e -h -n -o -t" -- "$cur") )
            return 0
            ;;
        "sch export python-bom")
            COMPREPLY=( $(compgen -W "--help --output -h -o" -- "$cur") )
            return 0
            ;;
        "sch export svg")
            COMPREPLY=( $(compgen -W "--black-and-white --default-font --define-var --draw-hop-over --drawing-sheet --exclude-drawing-sheet --help --no-background-color --output --pages --theme --variant -D -b -e -h -n -o -t" -- "$cur") )
            return 0
            ;;
        "sch import")
            COMPREPLY=( $(compgen -W "--format --help --output --report-file --report-format -h -o" -- "$cur") )
            return 0
            ;;
        "sch upgrade")
            COMPREPLY=( $(compgen -W "--force --help -h" -- "$cur") )
            return 0
            ;;
        "sym")
            COMPREPLY=( $(compgen -W "diff downgrade export upgrade --help -h" -- "$cur") )
            return 0
            ;;
        "sym diff")
            COMPREPLY=( $(compgen -W "--exit-code-only --format --help --output -h -o" -- "$cur") )
            return 0
            ;;
        "sym downgrade")
            COMPREPLY=( $(compgen -W "--drop-approximations --dry-run --force --help --output --report --target -h -o" -- "$cur") )
            return 0
            ;;
        "sym export")
            COMPREPLY=( $(compgen -W "svg --help -h" -- "$cur") )
            return 0
            ;;
        "sym export svg")
            COMPREPLY=( $(compgen -W "--black-and-white --help --include-hidden-fields --include-hidden-pins --output --symbol --theme -h -o -s -t" -- "$cur") )
            return 0
            ;;
        "sym upgrade")
            COMPREPLY=( $(compgen -W "--force --help --output -h -o" -- "$cur") )
            return 0
            ;;
        "version")
            COMPREPLY=( $(compgen -W "--format --help -h" -- "$cur") )
            return 0
            ;;
    esac
}
complete -F _kicad_cli kicad-cli
