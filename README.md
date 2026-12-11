Simulates a batch distillation and performs VLE calcs using the UNIFAC method

<img width="1429" height="745" alt="image" src="https://github.com/user-attachments/assets/8cee6575-bb97-4b7f-bf9e-70bac51fc007" />
<img width="1429" height="746" alt="image" src="https://github.com/user-attachments/assets/efd5e66a-5a7a-4b5f-8b18-1a106ae59894" />

Does not handle electrolyte effects, formation of addition adducts (e.g. between water and aldehydes/ketones) and other reactive equilbria, vapour phase association or any other non-ideality in the vapour phase, components in solution approaching or exceeding their critical temperature

There is some support for VLLE, however the solution is very unstable, especially for hydrocarbons/water mixture

Reference for the UNIFAC implementation and test case is _An Introduction to Chemical Engineering Thermodynamics_
Reference for LLE solution is _Chemical Thermodynamics for Process Simulation_
