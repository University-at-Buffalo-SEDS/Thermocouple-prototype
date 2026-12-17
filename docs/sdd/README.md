# Thermocouple Prototype firmware design

This Software Design Document describes the firmware at `3025912ed3ac`. Timing values come from the source and build defaults. They have not been measured on hardware.

[Read the PDF](../thermocouple-prototype-SDD.pdf) · [Download the Overleaf project](../thermocouple-prototype-SDD-Overleaf.zip)

Edit `sections/` for the write-up and `figures/` for TikZ diagrams. Update the firmware revision in `sections/guide.tex` and this file when refreshing the design. To use Overleaf, upload the ZIP as a new project and select XeLaTeX and `main.tex`.

## Rebuild both deliverables

From this directory with TeX Live and zip installed, run

```sh
latexmk -xelatex -interaction=nonstopmode -halt-on-error -outdir=build main.tex
cp build/main.pdf ../thermocouple-prototype-SDD.pdf
zip -FS ../thermocouple-prototype-SDD-Overleaf.zip main.tex metadata.tex layout.tex ubseds-brand.sty README.md assets/README.md assets/ubseds-logo.png sections/*.tex figures/*.tex
```

## Host checks

From the firmware repository root, run

```sh
python3 -B -m unittest discover -s tests
```

46 selected host checks passed. Recheck the configuration and timing on the target before treating these values as measured performance.
