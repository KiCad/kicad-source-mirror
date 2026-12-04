import subprocess
import json
import re
import os
import sys

# --- Tree Generation Logic ---

KICAD_CLI = "kicad-cli"
ENV = os.environ.copy()
ENV["KICAD_RUN_FROM_BUILD_DIR"] = "1"

def get_help(args):
    cmd = [KICAD_CLI] + args + ["-h"]
    try:
        result = subprocess.run(cmd, capture_output=True, text=True, env=ENV)
        return result.stdout
    except OSError as e:
        sys.exit(f"Cannot run {KICAD_CLI}: {e}")

def parse_help(help_text):
    subcommands = {}
    # [flags, description] per declaration, so only flags declared together are aliases
    options = []

    lines = help_text.split('\n')
    section = None

    for line in lines:
        line = line.strip()
        if not line:
            continue

        if line.startswith("Subcommands:"):
            section = "subcommands"
            continue
        elif line.startswith("Optional arguments:") or line.startswith("Arguments:"):
            section = "options"
            continue

        if section == "subcommands":
            match = re.match(r'^([a-z0-9_-]+)\s+(.*)$', line)
            if match:
                subcommands[match.group(1)] = match.group(2).strip()

        if section == "options":
            # Wrapped description lines mention other flags but declare none
            if not line.startswith("-"):
                if options:
                    options[-1][1] = (options[-1][1] + " " + line).strip()

                continue

            parts = re.split(r'\s{2,}', line, maxsplit=1)
            flags_part = parts[0]
            description = parts[1] if len(parts) > 1 else ""

            flags = re.findall(r'(-[a-zA-Z0-9]|--[a-zA-Z0-9_-]+)', flags_part)
            options.append([flags, description])

    # argparse gives a flag declared twice (pcb render -h) to its last declaration
    owner = {flag: i for i, (flags, desc) in enumerate(options) for flag in flags}
    options = [[[flag for flag in flags if owner[flag] == i], desc] for i, (flags, desc) in enumerate(options)]

    return subcommands, [entry for entry in options if entry[0]]

def explore(path):
    sys.stderr.write(f"Exploring {' '.join(path)}\n")
    help_text = get_help(path)
    subs_map, opts_map = parse_help(help_text)

    tree = {
        "options": opts_map,
        "subcommands": {},
        "subcommand_descriptions": subs_map
    }

    for sub in subs_map.keys():
        tree["subcommands"][sub] = explore(path + [sub])

    return tree

# --- Zsh Completion Generation Logic ---

def escape_desc(desc):
    return desc.replace("'", "'\\''").replace("[", "\\[").replace("]", "\\]")

def generate_zsh_completion(tree):
    lines = []
    lines.append("#compdef kicad-cli")
    lines.append("")

    # Helper to generate function name from path
    def get_func_name(path):
        if not path:
            return "_kicad_cli"
        return "_kicad_cli_" + "_".join(path).replace("-", "_")

    all_functions = []

    def visit(node, path):
        func_name = get_func_name(path)

        current_func_lines = []
        current_func_lines.append(f"{func_name}() {{")
        current_func_lines.append("    local context state state_descr line")
        current_func_lines.append("    typeset -A opt_args")
        current_func_lines.append("")

        # Prepare arguments list
        args = []

        # Add options
        for flags, desc in sorted(node.get("options", []), key=lambda entry: sorted(entry[0])):
            pair = sorted(flags)
            opt = pair[0]
            desc_escaped = escape_desc(desc)

            if len(pair) > 1:
                exclusion = " ".join(pair)
                brace = ",".join(pair)
                args.append(f"        '({exclusion})'{{{brace}}}'[{desc_escaped}]' \\")
            else:
                args.append(f"        '{opt}[{desc_escaped}]' \\")

        subcommands = node.get("subcommands", {})
        sub_descs = node.get("subcommand_descriptions", {})

        sub_cmds_func = func_name + "_commands"

        if subcommands:
            args.append(f"        '1: :{sub_cmds_func}' \\")
            args.append("        '*:: :->args' \\")

        current_func_lines.append("    _arguments -C \\")
        for arg in args:
            current_func_lines.append(arg)
        current_func_lines.append("        && return 0")

        if subcommands:
            current_func_lines.append("")
            current_func_lines.append("    case $state in")
            current_func_lines.append("        (args)")
            current_func_lines.append("            case $words[1] in")

            for sub in sorted(subcommands.keys()):
                sub_func = get_func_name(path + [sub])
                current_func_lines.append(f"                ({sub})")
                current_func_lines.append(f"                    {sub_func}")
                current_func_lines.append("                    ;;")

            current_func_lines.append("            esac")
            current_func_lines.append("            ;;")
            current_func_lines.append("    esac")

            # Define the aux function for subcommands
            aux_lines = []
            aux_lines.append(f"{sub_cmds_func}() {{")
            aux_lines.append("    local -a commands")
            aux_lines.append("    commands=(")
            for sub in sorted(subcommands.keys()):
                desc = sub_descs.get(sub, "")
                desc_escaped = escape_desc(desc)
                aux_lines.append(f"        '{sub}:{desc_escaped}'")
            aux_lines.append("    )")
            aux_lines.append("    _describe -t commands 'command' commands")
            aux_lines.append("}")

            # Add aux function to global list
            all_functions.append("\n".join(aux_lines))

        current_func_lines.append("}")
        current_func_lines.append("")

        # Add current function to global list
        all_functions.append("\n".join(current_func_lines))

        # Recurse
        for sub in sorted(subcommands.keys()):
            visit(subcommands[sub], path + [sub])

    visit(tree, [])

    lines.extend(all_functions)

    lines.append("")
    # Autoloaded from fpath, this file runs on the first Tab and must complete then too
    lines.append("if [[ \"$funcstack[1]\" == \"_kicad-cli\" ]]; then")
    lines.append("    _kicad_cli \"$@\"")
    lines.append("elif type compdef >/dev/null 2>&1; then")
    lines.append("    compdef _kicad_cli kicad-cli")
    lines.append("fi")

    return "\n".join(lines)

if __name__ == "__main__":
    tree = explore([])

    # An empty tree would silently replace the committed completions
    if not tree["subcommands"]:
        sys.exit(f"{KICAD_CLI} -h listed no commands")

    print(generate_zsh_completion(tree))
