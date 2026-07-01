{
  description = "fbeyes - an xeyes clone rendered directly onto the Linux framebuffer (/dev/fb0)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachSystem [ "x86_64-linux" "aarch64-linux" ] (system:
      let
        pkgs = import nixpkgs { inherit system; };
      in
      {
        packages.default = pkgs.stdenv.mkDerivation {
          pname = "fbeyes";
          version = "0.1.0";

          src = ./.;

          nativeBuildInputs = [ pkgs.cmake ];

          # fbeyes.c only needs libc and libm (both provided by stdenv);
          # no extra buildInputs required.

          meta = with pkgs.lib; {
            description = "xeyes clone drawn straight to /dev/fb0, no X11/Wayland";
            license = licenses.mit;
            platforms = platforms.linux;
            mainProgram = "fbeyes";
          };
        };

        apps.default = {
          type = "app";
          program = "${self.packages.${system}.default}/bin/fbeyes";
        };

        devShells.default = pkgs.mkShell {
          packages = [ pkgs.cmake pkgs.gcc pkgs.gdb pkgs.ninja ];

          shellHook = ''
            echo "fbeyes dev shell. Build with:"
            echo "  cmake -B build -G Ninja && cmake --build build"
            echo "Run with sudo from a real VT (Ctrl+Alt+F3 etc), not over SSH/X:"
            echo "  sudo ./build/fbeyes"
          '';
        };
      });
}
