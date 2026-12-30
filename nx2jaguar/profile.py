"""nx2j profile: only write the generated files (every other command does it too)."""
HELP = "write the project's generated header and settings"


def arguments(parser):
    pass


def run(project, args):
    print(f"{project.path('gen')}: nx_profile.h, nx_env.sh, project.json")
