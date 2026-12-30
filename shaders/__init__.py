"""Offline shader work: translates what a game asked for, and makes the files the PS4 reads instead. README.md."""
from nx2jaguar.project import ProjectError


class ShaderError(ProjectError):
    """Something the person has to put right, in words for them."""
