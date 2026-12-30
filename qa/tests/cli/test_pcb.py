#
# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright (C) 2023 Mark Roszko <mark.roszko@gmail.com>
# Copyright (C) 2023 Roberto Fernandez Bautista <roberto.fer.bau@gmail.com>
# Copyright (C) 2023 KiCad Developers
#
#  This program is free software; you can redistribute it and/or modify
#  it under the terms of the GNU General Public License as published by
#  the Free Software Foundation; either version 2 of the License, or
#  (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with this program.  If not, see <https://www.gnu.org/licenses/>.
#

import csv
import utils
from pathlib import Path
import pytest
import re
from typing import List, Tuple
from conftest import KiTestFixture
import sys


@pytest.mark.parametrize("rule", [
    '(rule test (condition "A.intersectsFrontCourtyard(B.Parent)") '
    '(constraint assertion "A.Type == \'Graphic\'"))',
    '(rule test (constraint assertion "A.intersectsFrontCourtyard(B.Parent)"))',
])
def test_pcb_drc_rejects_unavailable_second_item(kitest: KiTestFixture, tmp_path: Path, rule: str):
    source = kitest.get_data_file_path("cli/basic_test/basic_test.kicad_pcb")
    board = tmp_path / source.name
    board.write_bytes(source.read_bytes())
    board.with_suffix(".kicad_dru").write_text("(version 1)\n" + rule, encoding="utf-8")
    report = tmp_path / "drc.json"

    stdout, stderr, exitcode = utils.run_and_capture([
        utils.kicad_cli(), "pcb", "drc", "--format", "json", "-o", str(report), str(board)
    ])

    assert exitcode == 3
    assert "Item 'B' is not available" in stdout + stderr
    assert not report.exists()


def test_pcb_drc_refills_tied_legacy_zones(kitest: KiTestFixture, tmp_path: Path):
    # Legacy (tstamp 0) zones share a UUID, so equal-priority zones tie both ways
    source = kitest.get_data_file_path("cli/tied_legacy_zones/bb-tb6612fng.kicad_pcb")
    board = tmp_path / source.name
    board.write_bytes(source.read_bytes())
    report = tmp_path / "drc.json"

    _, _, exitcode = utils.run_and_capture([
        utils.kicad_cli(), "pcb", "drc", "--refill-zones", "--format", "json", "-o", str(report), str(board)
    ], timeout=60)

    assert exitcode == 0


def get_generated_path(kitest: KiTestFixture,
                       input_file: Path,
                       test_name: str,
                       layer_name: str,
                       ) -> Tuple[Path, str]:
    layer_name_fixed = "-" + layer_name.replace( ".", "_" )
    generated_dir = str( kitest.get_output_path( "cli/{}/{}/".format( test_name, input_file.stem ) ) )
    generated_name = input_file.stem + layer_name_fixed + "-generated" + input_file.suffix
    generated_path = Path( generated_dir + "/" + generated_name )

    if generated_path.exists():
        generated_path.unlink()  # Delete file

    return [generated_path, layer_name_fixed]


def run_and_check_export_command(kitest: KiTestFixture,
                                 command: List[str],
                                 expected_output_file: Path):
    assert not expected_output_file.exists()

    stdout, stderr, exitcode = utils.run_and_capture( command )
    assert exitcode == 0
    # Don't assert stderr (legacy fills will have errors)
    assert stdout is not None
    assert expected_output_file.exists()

    kitest.add_attachment( expected_output_file )


@pytest.mark.parametrize("test_file,layers_to_test",
                         [
                            (
                                "cli/artwork_generation_regressions/ZoneFill-4.0.7.kicad_pcb",
                                ["F.Cu","B.Cu"]
                            ),
                            (   "cli/artwork_generation_regressions/ZoneFill-Legacy.brd",
                                ["F.Cu","B.Cu"]
                            )
                         ])
def test_pcb_export_svg( kitest: KiTestFixture,
                         test_file: str,
                         layers_to_test: List[str] ):

    input_file = kitest.get_data_file_path( test_file )

    for layer_name in layers_to_test:
        generated_svg_path, layer_name_fixed = get_generated_path( kitest,
                                                                   input_file.with_suffix( ".svg" ),
                                                                   "export_svg",
                                                                   layer_name )

        command = [utils.kicad_cli(), "pcb", "export", "svg", "--page-size-mode", "1",  # 1=Current page size
                   "--exclude-drawing-sheet", "--black-and-white", "--layers", layer_name,
                   "-o", str(generated_svg_path), str(input_file)]

        run_and_check_export_command( kitest, command, generated_svg_path )

        svg_source_path = str( input_file.with_suffix( "" ) )
        svg_source_path += layer_name_fixed + ".svg"

        # This test works only with Python >= 3.9 because it uses a pathlib function only existing
        # in 3.9 and newer. So skip it for previous versions
        if sys.hexversion >= 0x03090000 :
            # Comparison DPI = 850 => 1px == 30um. I.e. allowable error of 90 um after eroding
            assert utils.svgs_are_equivalent( str( generated_svg_path ), svg_source_path, 850,
                                              diff_handler=kitest.add_attachment )


@pytest.mark.parametrize("test_file,layers_to_test",
                         [
                            (
                                "cli/artwork_generation_regressions/ZoneFill-4.0.7.kicad_pcb",
                                ["F.Cu","B.Cu"]
                            ),
                            (   "cli/artwork_generation_regressions/ZoneFill-Legacy.brd",
                                ["F.Cu","B.Cu"]
                            )
                         ])
def test_pcb_export_png( kitest: KiTestFixture,
                         test_file: str,
                         layers_to_test: List[str] ):

    input_file = kitest.get_data_file_path( test_file )

    for layer_name in layers_to_test:
        output_dir = kitest.get_output_path( "cli/export_png/{}/{}/".format(
                input_file.stem, layer_name.replace( ".", "_" ) ) )

        if output_dir.exists():
            import shutil
            shutil.rmtree( output_dir )

        output_dir.mkdir( parents=True, exist_ok=True )

        command = [utils.kicad_cli(), "pcb", "export", "png", "--dpi", "300",
                   "--black-and-white", "--layers", layer_name,
                   "-o", str(output_dir), str(input_file)]

        stdout, stderr, exitcode = utils.run_and_capture( command )
        # Don't assert stderr (legacy fills will have errors)
        assert exitcode == 0
        assert stdout is not None

        png_files = list( output_dir.glob( "*.png" ) )
        assert len( png_files ) == 1, \
            "Expected 1 PNG file in output dir, found {}".format( len( png_files ) )

        generated_png_path = png_files[0]
        kitest.add_attachment( generated_png_path )

        # Verify the filename contains the board stem
        assert generated_png_path.stem.startswith( input_file.stem ), \
            "Unexpected output filename: {}".format( generated_png_path.name )

        assert not utils.image_is_blank( str( generated_png_path ) )

        # FIXME: add golden/reference PNG comparison using utils.images_are_equal()
        # for regression testing (see test_pcb_export_svg for the pattern)


@pytest.mark.skipif(not utils.is_gerbview_available(), reason="Requires gerbview kiface (kicad-cli gerber)")
@pytest.mark.parametrize("test_file,layers_to_test,max_diff_percent",
                         [
                            (
                                "cli/artwork_generation_regressions/ZoneFill-4.0.7.kicad_pcb",
                                ["F.Cu","B.Cu"],
                                0.5
                            ),
                            (   "cli/artwork_generation_regressions/ZoneFill-Legacy.brd",
                                ["F.Cu","B.Cu"],
                                0.5
                            ),
                            (
                                # Regression for https://gitlab.com/kicad/code/kicad/-/issues/24143:
                                # gr_poly shapes whose outline contains a degenerate
                                # near-zero-width "spike" must keep that spike (drawn as a thick
                                # stroke) when exported to gerber. Fracture/Simplify drops
                                # the spike from the fill, so the stroke must be plotted from the
                                # unfractured outline.
                                "cli/artwork_generation_regressions/Issue24143.kicad_pcb",
                                ["F.Cu"],
                                0.0
                            )
                         ])
def test_pcb_export_gerber( kitest: KiTestFixture,
                            test_file: str,
                            layers_to_test: List[str],
                            max_diff_percent: float ):

    input_file = kitest.get_data_file_path( test_file )

    for layer_name in layers_to_test:
        output_dir = kitest.get_output_path( "cli/export_gerber/{}/{}/".format(
                input_file.stem, layer_name.replace( ".", "_" ) ) )

        if output_dir.exists():
            import shutil
            shutil.rmtree( output_dir )

        output_dir.mkdir( parents=True, exist_ok=True )

        command = [utils.kicad_cli(), "pcb", "export", "gerbers", "--no-x2", "--use-drill-file-origin",
                   "--layers", layer_name,
                   "-o", str(output_dir), str(input_file)]

        stdout, stderr, exitcode = utils.run_and_capture( command )
        assert exitcode == 0
        assert stdout is not None

        gerber_files = [f for f in output_dir.iterdir() if not f.name.endswith( ".gbrjob" )]
        assert len( gerber_files ) == 1, \
            "Expected 1 gerber file in output dir, found {}".format( len( gerber_files ) )

        generated_gerber_path = gerber_files[0]
        kitest.add_attachment( generated_gerber_path )

        gbr_source_path = str( input_file.with_suffix( "" ) )
        layer_name_fixed = "-" + layer_name.replace( ".", "_" )
        gbr_source_path += layer_name_fixed + ".gbr"

        assert utils.gerbers_are_equivalent( str( generated_gerber_path ), gbr_source_path,
                                             diff_handler=kitest.add_attachment,
                                             max_diff_percent=max_diff_percent )


@pytest.mark.parametrize("test_file,golden_name,output_dir,skip_line_count,cli_args",
                         [
                            (
                                "cli/basic_test/basic_test.kicad_pcb",
                                "basic_test_excellon_default.drl",
                                "basic_test/drills/excellon_default/",
                                5,
                                ["--format","excellon"]
                            ),
                            (
                                "cli/basic_test/basic_test.kicad_pcb",
                                "basic_test_excellon_inches.drl",
                                "basic_test/drills/excellon_inches/",
                                5,
                                ["--format","excellon","-u","in"]
                            ),
                            (
                                "cli/basic_test/basic_test.kicad_pcb",
                                "basic_test_excellon_mirror.drl",
                                "basic_test/drills/excellon_mirror/",
                                5,
                                ["--format","excellon","--excellon-mirror-y"]
                            ),
                            (
                                "cli/basic_test/basic_test.kicad_pcb",
                                "basic_test-PTH-drl.gbr",
                                "basic_test/drills/gerber_default/",
                                9,
                                ["--format","gerber"]
                            )
                         ])
def test_pcb_export_drill( kitest: KiTestFixture,
                         test_file: str,
                         golden_name: str,
                         output_dir: str,
                         skip_line_count: int,
                         cli_args: List[str]  ):

    input_file = kitest.get_data_file_path( test_file )

    output_path =  kitest.get_output_path( "cli/{}/".format( output_dir ) )

    command = [utils.kicad_cli(), "pcb", "export", "drill"]
    command.extend( cli_args )
    command.append( "-o" )
    command.append( str( output_path ) )
    command.append( str( input_file ) )

    stdout, stderr, exitcode = utils.run_and_capture( command )

    print(stdout)

    assert exitcode == 0
    assert stdout is not None

    stdout_regex = re.search("Created file '(.+)'", stdout)
    assert stdout_regex

    output_drill_path = Path( stdout_regex.group(1) )
    assert output_drill_path.exists()

    kitest.add_attachment( output_drill_path )

    compare_filepath = kitest.get_data_file_path( "cli/basic_test/{}".format( golden_name ) )
    assert utils.textdiff_files( compare_filepath, output_drill_path, skip_line_count )


def test_pcb_export_bom_test_points(kitest: KiTestFixture, tmp_path: Path):
    """Export test pad locations for a fixture, including bare pads excluded per KLC F8.1."""
    def export(board: str, *options: str):
        out = tmp_path / "testpoints.csv"
        out.unlink(missing_ok=True)
        stdout, stderr, exitcode = utils.run_and_capture([
            utils.kicad_cli(), "pcb", "export", "bom",
            "--filter", "TP*", "--filter-scope", "reference", *options,
            "--fields", "Reference,${NET_NAME(1)},${PROPERTY.Position_X},${PROPERTY.Position_Y},${PROPERTY.Layer}",
            "--labels", "Reference,Net,X,Y,Layer",
            "-o", str(out), str(kitest.get_data_file_path(board))
        ])
        assert exitcode == 0, stdout + stderr

        with out.open(encoding="utf-8", newline="") as output:
            return list(csv.reader(output))

    board = "pcbnew/issue24951/issue24951.kicad_pcb"
    header = ["Reference", "Net", "X", "Y", "Layer"]
    points = [
        ["TP1", "Net-(U4-U0TXD{slash}PROG{slash}GPIO43)", "93.66 mm", "87.56 mm", "F.Cu"],
        ["TP2", "Net-(U4-U0RXD{slash}PROG{slash}GPIO44)", "93.16 mm", "84.65 mm", "F.Cu"],
        ["TP3", "BTN3", "80.26 mm", "88.42 mm", "F.Cu"],
        ["TP4", "+3V3", "93.92 mm", "105.82 mm", "F.Cu"],
        ["TP5", "GND", "93.92 mm", "108.36 mm", "F.Cu"],
        ["TP6", "SCL", "82.99 mm", "93.58 mm", "F.Cu"],
        ["TP7", "SDA", "82.09 mm", "91.79 mm", "F.Cu"],
    ]

    assert export(board, "--exclude-dnp") == [header] + [p for p in points if p[0] not in ("TP4", "TP5")]
    assert export(board, "--exclude-dnp", "--include-excluded-from-bom") == [header] + points

    # Both pads on this board are DNP, and TP4 is also excluded from the BOM.
    board = "pcbnew/issue26111.kicad_pcb"
    assert export(board, "--include-excluded-from-bom") == [
        header,
        ["TP2", "/Debugger/SWD_TRG.~{RESET}", "165.36 mm", "102.48 mm", "B.Cu"],
        ["TP4", "GND", "165.51 mm", "107.48 mm", "B.Cu"],
    ]
    assert export(board, "--exclude-dnp", "--include-excluded-from-bom") == [header]


def test_pcb_export_pos_exclude_bom(kitest: KiTestFixture, tmp_path: Path):
    source = kitest.get_data_file_path("pcbnew/issue5830.kicad_pcb")
    board = tmp_path / source.name

    # Flag D2 as excluded from BOM, the stock board has no such footprint
    text = source.read_text(encoding="utf-8")
    d2 = text.index('(property "Reference" "D2"')
    attr = text.index("(attr smd)", d2)
    board.write_text(text[:attr] + "(attr smd exclude_from_bom)" + text[attr + len("(attr smd)"):], encoding="utf-8")

    def export(*options: str) -> str:
        out = tmp_path / "pos.pos"
        out.unlink(missing_ok=True)
        stdout, stderr, exitcode = utils.run_and_capture(
            [utils.kicad_cli(), "pcb", "export", "pos", *options, "-o", str(out), str(board)])
        assert exitcode == 0, stdout + stderr
        return out.read_text(encoding="utf-8")

    plain = export()
    assert re.search(r"^D1 ", plain, re.M) and re.search(r"^D2 ", plain, re.M)

    excluded = export("--exclude-bom")
    assert re.search(r"^D1 ", excluded, re.M) and not re.search(r"^D2 ", excluded, re.M)


@pytest.mark.parametrize("mode", [[], ["--use-contours"]])
def test_pcb_export_dxf_exclude_value(kitest: KiTestFixture, tmp_path: Path, mode: List[str]):
    board = kitest.get_data_file_path("pcbnew/issue5830.kicad_pcb")

    def export(name: str, *options: str) -> int:
        out = tmp_path / name
        stdout, stderr, exitcode = utils.run_and_capture(
            [utils.kicad_cli(), "pcb", "export", "dxf", "--layers", "F.Fab", *mode, *options, "-o", str(out),
             str(board)])
        assert exitcode == 0, stdout + stderr
        return (out / "issue5830-F_Fab.dxf").stat().st_size

    # Value and reference text are plotted on F.Fab, so each exclusion shrinks the file
    both = export("both")
    no_value = export("no_value", "--exclude-value")
    neither = export("neither", "--exclude-value", "--exclude-refdes")

    assert both > no_value > neither


def test_pcb_export_dxf_contours_hide_dnp(kitest: KiTestFixture, tmp_path: Path):
    board = kitest.get_data_file_path("pcbnew/issue22475/issue22475.kicad_pcb")

    def export(name: str, *options: str) -> int:
        out = tmp_path / name
        stdout, stderr, exitcode = utils.run_and_capture(
            [utils.kicad_cli(), "pcb", "export", "dxf", "--layers", "F.Fab", "--use-contours", *options, "-o",
             str(out), str(board)])
        assert exitcode == 0, stdout + stderr
        return (out / "issue22475-F_Fab.dxf").stat().st_size

    # DNP footprints carry text on F.Fab, so hiding them shrinks the file
    assert export("shown") > export("hidden", "--hide-DNP-footprints-on-fab-layers")


def test_pcb_define_var(kitest: KiTestFixture, tmp_path: Path):
    board = kitest.get_data_file_path("cli/basic_test/basic_test.kicad_pcb")
    command = [utils.kicad_cli(), "pcb", "export", "pdf", "-l", "F.Cu", "-o", str(tmp_path / "out.pdf")]

    _, stderr, exitcode = utils.run_and_capture(command + ["-D", "URL", str(board)])
    assert exitcode == 1
    assert "'URL'" in stderr

    # Only the first equals sign separates the name from the value
    _, _, exitcode = utils.run_and_capture(command + ["-D", "URL=https://example.com/?a=b", str(board)])
    assert exitcode == 0
