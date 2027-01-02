{ self }:
{ config, lib, pkgs, ... }:

let
  cfg = config.programs.zwwm;
  zw = import ./zw-format.nix { inherit lib; };
  compositorConfig = zw.render cfg.settings + cfg.extraConfig;
  ztermConfig = zw.render cfg.zterm.settings + cfg.zterm.extraConfig;
  uncheckedConfig = pkgs.writeText "config.zw" compositorConfig;
  checkedConfig = pkgs.runCommandLocal "config.zw" { } ''
    ${lib.getExe' cfg.package "zwwm"} --check-config ${uncheckedConfig}
    cp ${uncheckedConfig} "$out"
  '';
in {
  options.programs.zwwm = {
    enable = lib.mkEnableOption "configuring the zwwm Wayland compositor";

    package = lib.mkOption {
      type = lib.types.nullOr lib.types.package;
      default = self.lib.mkZwwm pkgs { };
      defaultText = lib.literalMD "this flake's zwwm, built against your nixpkgs";
      description = ''
        zwwm package to install and to check the configuration with. Null installs nothing and
        skips the check, for when zwwm comes from somewhere else.
      '';
    };

    settings = lib.mkOption {
      type = zw.type;
      default = { };
      example = lib.literalExpression ''{
        layout = { default = "master-stack"; inner-gap = 8; };
        bind = [
          [ "Mod4" "Return" "exec" "zterm" ]
          [ "" "XF86AudioMute" "exec" "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle" "locked" ]
        ];
        rule = [ { match.app-id = "mpv"; set.floating = true; } ];
      }'';
      description = ''
        zw settings written to {file}`$XDG_CONFIG_HOME/zwwm/config.zw`. `bind`, `rule` and
        `layer-rule` take lists. Path values, such as shader sources, are copied to the Nix store.
      '';
    };

    extraConfig = lib.mkOption {
      type = lib.types.lines;
      default = "";
      example = lib.literalExpression "builtins.readFile ./config.zw";
      description = "Native zw configuration appended after {option}`programs.zwwm.settings`.";
    };

    checkConfig = lib.mkOption {
      type = lib.types.bool;
      default = true;
      description = ''
        Run `zwwm --check-config` while building, so that a broken configuration fails the build.
        Turn it off when the configuration imports files from outside the Nix store.
      '';
    };

    zterm = {
      enable = lib.mkEnableOption "the Wayland-native zterm terminal";

      package = lib.mkOption {
        type = lib.types.nullOr lib.types.package;
        default = (pkgs.extend self.overlays.default).zterm;
        defaultText = lib.literalMD "this flake's zterm, built against your nixpkgs";
        description = "zterm package to install. Null installs nothing.";
      };

      settings = lib.mkOption {
        type = zw.type;
        default = { };
        example = lib.literalExpression ''{
          font = { mono = "JetBrainsMono Nerd Font Mono"; size = 14; };
          cursor = { shape = "beam"; blink = true; };
        }'';
        description = "zw settings written to {file}`$XDG_CONFIG_HOME/zterm/config.zw`.";
      };

      extraConfig = lib.mkOption {
        type = lib.types.lines;
        default = "";
        description = "Native zw configuration appended after {option}`programs.zwwm.zterm.settings`.";
      };
    };
  };

  config = lib.mkMerge [
    (lib.mkIf cfg.enable {
      home.packages = lib.optional (cfg.package != null) cfg.package;
      xdg.configFile."zwwm/config.zw" = lib.mkIf (compositorConfig != "") {
        source = if cfg.checkConfig && cfg.package != null then checkedConfig else uncheckedConfig;
      };
    })
    (lib.mkIf cfg.zterm.enable {
      home.packages = lib.optional (cfg.zterm.package != null) cfg.zterm.package;
      xdg.configFile."zterm/config.zw" = lib.mkIf (ztermConfig != "") { text = ztermConfig; };
    })
  ];
}
