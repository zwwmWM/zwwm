{ lib }:

let
  valueType = (lib.types.nullOr (lib.types.oneOf [
    lib.types.bool
    lib.types.int
    lib.types.float
    lib.types.str
    lib.types.path
    (lib.types.listOf valueType)
    (lib.types.attrsOf valueType)
  ])) // { description = "a zw configuration value"; };

  # "\$" passes through: it is zw's literal dollar sign.
  quote = text: "\"${builtins.replaceStrings
    [ "\\$" "\\" "\"" "\n" "\t" "\r" ]
    [ "\\$" "\\\\" "\\\"" "\\n" "\\t" "\\r" ]
    text}\"";

  # zw rejects more than three decimal places, and toString always prints six.
  renderFloat = value:
    let
      thousandths = builtins.floor (value * 1000.0 + 0.5);
      error = value * 1000.0 - thousandths;
      size = if thousandths < 0 then -thousandths else thousandths;
    in
      if error > 1.0e-6 || error < -1.0e-6
      then throw "zw decimals have at most 3 places: ${toString value}"
      else "${lib.optionalString (thousandths < 0) "-"}${toString (size / 1000)}.${lib.fixedWidthNumber 3 (lib.mod size 1000)}";

  identifier = name: builtins.match "[A-Za-z_][A-Za-z0-9_-]*" name != null;
  field = name: if identifier name then name else quote name;
  renderValue = value:
    if value == null then "null"
    else if builtins.isBool value then (if value then "true" else "false")
    else if builtins.isInt value then toString value
    else if builtins.isFloat value then renderFloat value
    else if lib.isStringLike value then quote "${value}"
    else if builtins.isList value then "[${lib.concatMapStringsSep ", " renderValue value}]"
    else if builtins.isAttrs value then "{ ${lib.concatStringsSep " " (lib.mapAttrsToList (name: item: "${field name} = ${renderValue item}") value)} }"
    else throw "zw configuration values must be strings, numbers, booleans, paths, lists, objects, or null";

  renderBinding = binding:
    if !builtins.isList binding || !builtins.elem (builtins.length binding) [ 4 5 ]
    then throw "each zwwm binding requires modifiers, key, action, argument and optional flags"
    else "bind = ${lib.concatMapStringsSep ", " renderValue binding}\n";

  renderAssignment = name: value:
    if !identifier name then throw "invalid zw top-level setting name: ${name}"
    else if name == "bind" && builtins.isList value then
      lib.concatMapStrings renderBinding
        (if value == [ ] || builtins.isList (builtins.head value) then value else [ value ])
    else if builtins.elem name [ "rule" "layer-rule" ] && builtins.isList value then
      lib.concatMapStrings (rule: "${name} = ${renderValue rule}\n") value
    else "${name} = ${renderValue value}\n";

  # The last assignment wins in zw, so imports go first and the settings override them.
  order = settings:
    lib.optional (settings ? import) "import" ++ lib.remove "import" (builtins.attrNames settings);
in {
  type = lib.types.attrsOf valueType;
  render = settings: lib.concatMapStrings (name: renderAssignment name settings.${name}) (order settings);
}
