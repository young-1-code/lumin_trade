import { screen } from '@testing-library/react';
import { renderWithProviders } from './test/render';
import App from './App';

test('renders login page at /login', () => {
  renderWithProviders(<App />, { route: '/login' });
  expect(screen.getByRole('heading', { name: /登录/ })).toBeInTheDocument();
});
