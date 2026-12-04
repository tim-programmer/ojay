// Exported top-level `using` in a module (struct variable and enum) across both
// plain `#import` and named `M :: #import`, while `#scope_module` `using` stays
// private to the module.

#import "Basic";
#import "ExportUsing";
EU :: #import "ExportUsing";

#assert #exists(add);
#assert #exists(scale);
#assert #exists(WRITE);
#assert #exists(EU.add);
#assert #exists(EU.scale);
#assert #exists(EU.READ);
#assert !#exists(hidden_val);
#assert !#exists(EU.hidden_val);

main :: () {
    init_export_using();
    print("plain: % % %\n", add(3, 4), scale, cast(u32) (READ | WRITE));
    scale = 25;
    print("named: % % %\n", EU.add(5, 6), EU.scale, cast(u32) EU.WRITE);
    print("hidden: %\n", get_hidden());
}
