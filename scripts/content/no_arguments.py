"""For content scripts that always write the same files: --help prints what they do, any other argument is refused."""

import argparse


def refuse_arguments(description):
    argparse.ArgumentParser(description=description, formatter_class=argparse.RawDescriptionHelpFormatter).parse_args()
